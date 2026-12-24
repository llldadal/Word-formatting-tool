#include "EditorSession.h"

#include "CrossContainerCursor.h"
#include "DocxExporter.h"
#include "InteractionController.h"
#include "LayoutModule.h"
#include "PageCanvasGeometry.h"
#include "Selection.h"
#include "TextBoundary.h"

#include <QFileInfo>
#include <QImageReader>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <utility>
#include <QDebug>

namespace editor::app {
namespace {

using interaction::EditOp;
using interaction::EditRequest;

data::LayoutResult projectPages(const layout::v02::PagedLayoutResult& paged)
{
    data::LayoutResult result;
    result.documentRevision = paged.documentRevision;
    result.textLayouts = paged.textLayouts;
    if (!paged.pages.empty())
        result.contentRect = paged.pages.front().contentRect;

    // 编辑命令沿用容器 ID 和原文偏移。只把页内矩形投到画布的连续坐标。
    for (std::size_t i = 0; i < paged.pages.size(); ++i) {
        const auto& page = paged.pages[i];
        const auto offset = ui::pageOffset(paged, i);
        const auto paper = ui::canvasPageRect(paged, i);
        result.pageRect = result.pageRect.united(paper);
        result.layoutBounds = result.layoutBounds.united(paper).united(page.layoutBounds.translated(offset));
        for (auto box : page.containers) {
            box.rect.translate(offset);
            box.contentRect.translate(offset);
            box.outerRect.translate(offset);
            result.containers.push_back(std::move(box));
        }
        for (auto fragment : page.textFragments) {
            fragment.rect.translate(offset);
            result.textFragments.push_back(std::move(fragment));
        }
        for (auto image : page.images) {
            image.rect.translate(offset);
            result.images.push_back(std::move(image));
        }
    }
    return result;
}

qreal bodyDistance(const layout::v02::PagedLayoutResult& paged, qreal from, qreal to)
{
    if (paged.pages.size() <= 1)
        return to - from;
    const qreal stride = ui::pageOffset(paged, 1).y();
    const qreal boundaries = std::floor(to / stride) - std::floor(from / stride);
    return to - from - boundaries * (stride - paged.pages.front().contentRect.height());
}

data::ContainerId firstTextId(const data::ContainerNode& node)
{
    if (node.type == data::ContainerType::Text)
        return node.id;
    for (const auto& child : node.children) {
        const auto id = firstTextId(child);
        if (!id.isEmpty())
            return id;
    }
    return {};
}

const data::ParagraphInfo* paragraphAt(const data::TextContent& text, int offset)
{
    const auto paragraph = std::upper_bound(text.paragraphs.begin(), text.paragraphs.end(), offset,
        [](int position, const data::ParagraphInfo& info) { return position < info.range.start; });
    if (paragraph == text.paragraphs.begin())
        return nullptr;
    const auto& candidate = *(paragraph - 1);
    return offset <= candidate.range.end ? &candidate : nullptr;
}

void mergeStyle(data::TextStyle& style, const data::TextStyleOverride& change)
{
    if (change.fontFamily) style.fontFamily = *change.fontFamily;
    if (change.fontSizePt) style.fontSizePt = *change.fontSizePt;
    if (change.color) style.color = *change.color;
    if (change.bold) style.bold = *change.bold;
    if (change.italic) style.italic = *change.italic;
    if (change.underline) style.underline = *change.underline;
}

bool applyRequest(document::Document& document, const data::DocumentSnapshot& snapshot,
                  const EditRequest& request)
{
    const auto& id = request.containerId;
    const auto range = request.range;
    switch (request.op) {
    case EditOp::Insert:
    case EditOp::Replace:
        return document.replaceText(id, range, request.text);
    case EditOp::Delete:
        return document.replaceText(id, range, {});
    case EditOp::SetCharFormat:
        return document.applyTextStyle(id, range, request.charStyle);
    case EditOp::SetParagraphFormat: {
        const auto* text = interaction::findTextContent(snapshot, id);
        const auto* paragraph = text ? paragraphAt(*text, range.start) : nullptr;
        if (!paragraph)
            return false;
        if (request.paragraphFormat &&
            !document.setParagraphFormat(id, range.start, *request.paragraphFormat, paragraph->defaultStyle))
            return false;

        const auto role = request.role.value_or(paragraph->role);
        if (request.role || (request.headingLevel && role == data::ParagraphRole::Heading)) {
            const int level = request.headingLevel.value_or(paragraph->headingLevel);
            return document.setParagraphRole(id, range.start, role, level);
        }
        return true;
    }
    }
    return false;
}

QSize imageSize(const QString& path)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    auto size = reader.size();
    if (size.isEmpty())
        return reader.read().size();
    if (reader.transformation().testFlag(QImageIOHandler::TransformationRotate90))
        size.transpose();
    return size;
}

} // namespace

EditorSession::EditorSession(QObject* parent) : QObject(parent)
{
    newDocument();
}

bool EditorSession::newDocument()
{
    document::Document document;
    const auto textId = document.addText(QStringLiteral("root"));
    if (!textId) {
        emit editRejected(QStringLiteral("无法创建空白正文"));
        return false;
    }
    startDocument(std::move(document), *textId);
    return true;
}

bool EditorSession::loadSnapshot(const data::DocumentSnapshot& snapshot)
{
    QString error;
    auto document = document::Document::fromSnapshot(snapshot, &error);
    if (!document) {
        emit editRejected(error);
        return false;
    }
    auto textId = firstTextId(snapshot.root);
    if (textId.isEmpty()) {
        const auto added = document->addText(snapshot.root.id);
        if (!added) {
            emit editRejected(QStringLiteral("无法为文档添加正文"));
            return false;
        }
        textId = *added;
    }
    startDocument(std::move(*document), textId);
    return true;
}

void EditorSession::startDocument(document::Document document, const data::ContainerId& textId,
                                  QString filePath)
{
    setLayoutSnapshot(document.toSnapshot());
    state_ = interaction::makeInitialState(snapshot_, layout_, textId);
    dragAnchor_.reset();
    document_ = std::move(document);
    importedImages_.clear();
    containerSelection_.clear();
    preview_.reset();
    undoStack_.clear();
    redoStack_.clear();
    currentFilePath_ = std::move(filePath);
    savedRevision_ = snapshot_.revision;
    emit documentMetaChanged();
    emit changed(true);
}

io::DocumentIoResult EditorSession::openFile(const QString& path)
{
    auto loaded = io::loadDocument(path);
    if (!loaded.result.ok()) {
        emit editRejected(loaded.result.errorMessage);
        return loaded.result;
    }
    QString error;
    auto document = document::Document::fromSnapshot(loaded.snapshot, &error);
    if (!document) {
        emit editRejected(error);
        return {io::DocumentIoStatus::FormatError, error};
    }
    startDocument(std::move(*document), firstTextId(loaded.snapshot.root), path);
    return {};
}

io::DocumentIoResult EditorSession::save()
{
    if (currentFilePath_.isEmpty())
        return {io::DocumentIoStatus::IoError, QStringLiteral("尚未指定保存路径")};
    return saveAs(currentFilePath_);
}

io::DocumentIoResult EditorSession::saveAs(const QString& path)
{
    const auto result = io::saveDocument(snapshot_, path);
    if (!result.ok()) {
        emit editRejected(result.errorMessage);
        return result;
    }
    currentFilePath_ = path;
    savedRevision_ = snapshot_.revision;
    emit documentMetaChanged();
    return result;
}

void EditorSession::setLayoutSnapshot(data::DocumentSnapshot snapshot)
{
    auto pages = layout::v02::composeLayout(snapshot);
    auto geometry = projectPages(pages);
    snapshot_ = std::move(snapshot);
    layout_ = std::move(geometry);
    pagedLayout_ = std::move(pages);
}

std::optional<data::ContainerId> EditorSession::insertImage(const QString& path, data::PlacementMode placement)
{
    const auto reject = [this](const QString& reason) -> std::optional<data::ContainerId> {
        emit editRejected(reason);
        return std::nullopt;
    };
    const bool floating = placement == data::PlacementMode::Floating;
    const auto active = document_.queryNode(state_.caret.containerId);
    const auto parentId = floating ? state_.caret.containerId : snapshot_.root.id;
    QRectF area = layout_.contentRect;
    data::ContainerGeometry geometry;
    geometry.margin = QMarginsF(0, 8, 0, 8);

    if (floating) {
        if (!active || active->node.type != data::ContainerType::Text ||
            active->parentId != snapshot_.root.id)
            return reject(QStringLiteral("请先把光标放在顶层正文中"));
        const auto box = std::find_if(layout_.containers.begin(), layout_.containers.end(),
            [&parentId](const auto& item) { return item.containerId == parentId; });
        if (box == layout_.containers.end())
            return reject(QStringLiteral("找不到当前正文的排版区域"));
        area = box->contentRect;
        geometry.margin = QMarginsF(8, 6, 8, 6);
    }

    const QFileInfo source(path);
    const auto canonical = source.canonicalFilePath();
    const auto resourceKey = canonical.isEmpty() ? source.absoluteFilePath() : canonical;
    const auto resourceId = importedImages_.value(resourceKey);
    const auto existing = snapshot_.resources.constFind(resourceId);
    const bool reuseImage = existing != snapshot_.resources.cend();
    const QSize originalSize = reuseImage ? existing->size() : imageSize(path);
    if (originalSize.isEmpty())
        return reject(QStringLiteral("无法读取图片 %1").arg(source.fileName()));

    const qreal maxWidth = area.width() * (floating ? 0.4 : 1)
        - geometry.margin.left() - geometry.margin.right();
    const qreal maxHeight = layout_.contentRect.height() * (floating ? 0.4 : 1)
        - geometry.margin.top() - geometry.margin.bottom();
    if (maxWidth <= 0 || maxHeight <= 0)
        return reject(QStringLiteral("正文区域太小，无法放入图片"));
    const auto scale = std::min({qreal(1), maxWidth / originalSize.width(), maxHeight / originalSize.height()});
    const QSizeF displaySize = QSizeF(originalSize) * scale;

    if (floating) {
        const qreal x = area.width() - geometry.margin.right() - displaySize.width();
        qreal y = qMax(geometry.margin.top(), bodyDistance(pagedLayout_, area.top(), state_.caret.rect.top()));
        const qreal left = area.left() + x - geometry.margin.left();
        for (const auto& box : layout_.containers) {
            if (box.parentId == parentId && box.outerRect.right() > left &&
                box.outerRect.left() < area.right())
                y = qMax(y, bodyDistance(pagedLayout_, area.top(), box.outerRect.bottom()) + geometry.margin.top());
        }
        geometry.position = QPointF(x, y);
    }

    // 图片及其位置一起提交。路径和资源 ID 的对应关系由会话保留。
    QString error;
    auto staged = document::Document::fromSnapshot(snapshot_, &error);
    if (!staged)
        return reject(error);
    const auto added = reuseImage ? staged->addImage(parentId, resourceId, displaySize)
                                  : staged->addImageFromFile(parentId, path, displaySize);
    if (!added || !staged->setContainerGeometry(*added, geometry))
        return reject(QStringLiteral("无法插入图片 %1").arg(source.fileName()));

    const auto insertedResource = staged->queryNode(*added)->node.image.resourceId;
    recordUndo();
    document_ = std::move(*staged);
    importedImages_.insert(resourceKey, insertedResource);
    finishEdit();
    return added;
}

const data::ParagraphInfo* EditorSession::currentParagraph() const
{
    const auto* text = interaction::findTextContent(snapshot_, state_.caret.containerId);
    return text ? paragraphAt(*text, state_.caret.offset) : nullptr;
}

data::TextStyle EditorSession::currentStyle() const
{
    const auto* text = interaction::findTextContent(snapshot_, state_.caret.containerId);
    if (!text)
        return {};
    const bool hasSelection = state_.selection && state_.selection->range.start < state_.selection->range.end;
    const int offset = hasSelection ? state_.selection->range.start : state_.caret.offset;
    auto style = text->defaultStyle;
    const auto* paragraph = paragraphAt(*text, offset);
    if (paragraph)
        style = layout::resolveParagraphStyle(style, *paragraph);
    const int character = (!hasSelection && paragraph && offset == paragraph->range.end && offset > paragraph->range.start)
        ? paragraph->range.end - 1
        : (offset == text->text.size() ? offset - 1 : offset);
    const auto span = std::lower_bound(text->formatSpans.begin(), text->formatSpans.end(), character,
        [](const data::TextFormatSpan& entry, int position) { return entry.range.end <= position; });
    if (span != text->formatSpans.end() && span->range.start <= character)
        mergeStyle(style, span->style);
    if (state_.pendingCharStyle)
        mergeStyle(style, *state_.pendingCharStyle);
    return style;
}

interaction::SelectionStyleSummary EditorSession::currentSelectionStyle() const
{
    if (state_.selection && state_.selection->range.start < state_.selection->range.end) {
        return interaction::inspectSelectionStyle(snapshot_, state_.selection->containerId, state_.selection->range);
    }

    auto summary = interaction::inspectSelectionStyle(
        snapshot_, state_.caret.containerId, {state_.caret.offset, state_.caret.offset});
    if (!summary.valid)
        return summary;

    if (state_.pendingCharStyle) {
        const auto& p = *state_.pendingCharStyle;
        if (p.fontFamily) summary.fontFamily = *p.fontFamily;
        if (p.fontSizePt) summary.fontSizePt = *p.fontSizePt;
        if (p.color) summary.color = *p.color;
        if (p.bold) summary.bold = *p.bold;
        if (p.italic) summary.italic = *p.italic;
        if (p.underline) summary.underline = *p.underline;
    }
    return summary;
}

interaction::ParagraphSelectionSummary EditorSession::currentParagraphSummary() const
{
    const bool hasSelection = state_.selection && state_.selection->range.start < state_.selection->range.end;
    const auto& containerId = hasSelection ? state_.selection->containerId : state_.caret.containerId;
    const data::TextRange focus = hasSelection
        ? state_.selection->range
        : data::TextRange{state_.caret.offset, state_.caret.offset};
    return interaction::inspectParagraphSelection(snapshot_, containerId, focus);
}

bool EditorSession::setParagraphAlignment(data::ParagraphAlignment alignment)
{
    const bool hasSelection = state_.selection && state_.selection->range.start < state_.selection->range.end;
    const auto& id = hasSelection ? state_.selection->containerId : state_.caret.containerId;
    const auto* content = interaction::findTextContent(snapshot_, id);
    if (!content)
        return false;
    const auto focus = hasSelection ? state_.selection->range
        : data::TextRange{state_.caret.offset, state_.caret.offset};
    interaction::InteractionOutput output;
    output.state = state_;
    for (const auto& range : interaction::paragraphRangesFor(snapshot_, id, focus)) {
        const auto* paragraph = paragraphAt(*content, range.start);
        if (!paragraph || paragraph->format.alignment == alignment)
            continue;
        auto format = paragraph->format;
        format.alignment = alignment;
        EditRequest request;
        request.containerId = id;
        request.range = range;
        request.op = EditOp::SetParagraphFormat;
        request.paragraphFormat = format;
        output.requests.push_back(std::move(request));
    }
    return accept(std::move(output));
}

void EditorSession::recordUndo()
{
    constexpr std::size_t maxHistory = 64;
    if (undoStack_.size() == maxHistory)
        undoStack_.pop_front();
    undoStack_.push_back({snapshot_, state_, containerSelection_});
    // 撤销或重做时恢复的是文档状态，输入法组合串仍由系统管理。
    undoStack_.back().state.preedit = {};
    redoStack_.clear();
}

void EditorSession::finishEdit()
{
    preview_.reset();
    dragAnchor_.reset();
    setLayoutSnapshot(document_.toSnapshot());
    if (interaction::findTextContent(snapshot_, state_.caret.containerId)) {
        state_ = interaction::refreshStateGeometry(state_, layout_);
    } else {
        state_ = interaction::makeInitialState(snapshot_, layout_, firstTextId(snapshot_.root));
    }
    emit changed(true);
}

bool EditorSession::restoreHistory(std::deque<HistoryEntry>& source, std::deque<HistoryEntry>& destination)
{
    if (source.empty())
        return false;
    auto snapshot = source.back().snapshot;
    snapshot.revision = snapshot_.revision + 1;
    QString error;
    auto document = document::Document::fromSnapshot(snapshot, &error);
    if (!document) {
        emit editRejected(error);
        return false;
    }
    destination.push_back({snapshot_, state_, containerSelection_});
    destination.back().state.preedit = {};
    state_ = std::move(source.back().state);
    containerSelection_ = std::move(source.back().containers);
    source.pop_back();
    document_ = std::move(*document);
    // 旧版本的图片资源 ID 可能已不存在，后续插图会重新校验缓存。
    importedImages_.clear();
    finishEdit();
    return true;
}

bool EditorSession::undo()
{
    return restoreHistory(undoStack_, redoStack_);
}

bool EditorSession::redo()
{
    return restoreHistory(redoStack_, undoStack_);
}

void EditorSession::selectContainer(const data::ContainerId& id, bool multi)
{
    containerSelection_.select(id, multi);
    state_.selection.reset();
    state_.selectionAnchor.reset();
    state_.preedit = {};
    dragAnchor_.reset();
    emit changed(false);
}

void EditorSession::clearContainerSelection()
{
    if (containerSelection_.empty())
        return;
    containerSelection_.clear();
    emit changed(false);
}

bool EditorSession::addContainer(data::ContainerType type, const data::ContainerId& parent)
{
    const auto& target = parent.isEmpty() ? snapshot_.root.id : parent;
    const auto id = type == data::ContainerType::Text ? document_.addText(target)
                                                      : document_.addGroup(target);
    if (!id) {
        emit editRejected(QStringLiteral("无法在此处新增容器"));
        return false;
    }
    recordUndo();
    containerSelection_.clear();
    if (type == data::ContainerType::Text)
        state_.caret = {*id, 0, {}};
    else
        containerSelection_.select(*id);
    state_.selection.reset();
    state_.selectionAnchor.reset();
    state_.preedit = {};
    state_.desiredCaretX.reset();
    finishEdit();
    return true;
}

bool EditorSession::removeSelectedContainers()
{
    if (containerSelection_.empty())
        return false;
    QString error;
    auto staged = document::Document::fromSnapshot(snapshot_, &error);
    if (!staged) {
        emit editRejected(error);
        return false;
    }
    for (const auto& id : containerSelection_.selectedIds) {
        if (staged->queryNode(id) && !staged->removeNode(id)) {
            emit editRejected(QStringLiteral("无法删除容器 %1").arg(id));
            return false;
        }
    }
    if (staged->toSnapshot().revision == snapshot_.revision)
        return false;
    recordUndo();
    document_ = std::move(*staged);
    containerSelection_.clear();
    finishEdit();
    return true;
}

const data::DocumentSnapshot& EditorSession::displaySnapshot() const
{
    return preview_ ? preview_->snapshot : snapshot_;
}

const data::LayoutResult& EditorSession::displayLayout() const
{
    return preview_ ? preview_->layout : layout_;
}

const layout::v02::PagedLayoutResult& EditorSession::displayPagedLayout() const
{
    return preview_ ? preview_->pages : pagedLayout_;
}

bool EditorSession::previewDrag(const data::ContainerId& id, const interaction::DragDropPlan& plan,
                                const data::ContainerGeometry& geometry)
{
    auto candidate = snapshot_;
    if (!interaction::ContainerDragEngine::applyPlanToCandidateSnapshot(candidate, id, plan, geometry)) {
        cancelDrag();
        return false;
    }
    candidate.revision = snapshot_.revision + 1;
    auto document = document::Document::fromSnapshot(candidate);
    if (!document) {
        cancelDrag();
        return false;
    }
    const auto before = document_.queryNode(id);
    const auto after = document->queryNode(id);
    if (!before || !after) {
        cancelDrag();
        return false;
    }
    const bool sameParent = before->parentId == after->parentId;
    const bool samePosition = sameParent && before->parentId &&
        document_.queryNode(*before->parentId)->childIds == document->queryNode(*after->parentId)->childIds;
    if (samePosition && before->node.geometry.position == after->node.geometry.position &&
        before->node.geometry.width == after->node.geometry.width &&
        before->node.image.displaySize == after->node.image.displaySize &&
        before->node.placement == after->node.placement) {
        cancelDrag();
        return false;
    }
    candidate = document->toSnapshot();
    auto pages = layout::v02::composeLayout(candidate);
    auto result = projectPages(pages);
    preview_.emplace(DragPreview{std::move(*document), std::move(candidate), std::move(result), std::move(pages)});
    emit changed(true);
    return true;
}

void EditorSession::cancelDrag()
{
    if (preview_) {
        preview_.reset();
        emit changed(true);
    }
}

bool EditorSession::commitDrag()
{
    if (!preview_)
        return false;
    recordUndo();
    document_ = std::move(preview_->document);
    snapshot_ = std::move(preview_->snapshot);
    layout_ = std::move(preview_->layout);
    pagedLayout_ = std::move(preview_->pages);
    preview_.reset();
    state_ = interaction::refreshStateGeometry(state_, layout_);
    emit changed(true);
    return true;
}

std::unique_ptr<QMimeData> EditorSession::copySelection() const
{
    if (containerSelection_.count() == 1) {
        if (const auto image = interaction::extractImagePayload(snapshot_, containerSelection_.selectedIds.front()))
            return interaction::buildImageMimeData(*image);
    } else if (containerSelection_.empty() && state_.selection) {
        if (const auto text = interaction::extractRichTextPayload(snapshot_, state_.selection->containerId,
                                                                  state_.selection->range))
            return interaction::buildRichTextMimeData(*text);
    }
    return {};
}

std::unique_ptr<QMimeData> EditorSession::cutSelection()
{
    if (!state_.preedit.text.isEmpty())
        return {};
    auto mime = copySelection();
    if (!mime)
        return {};
    if (!containerSelection_.empty())
        return removeSelectedContainers() ? std::move(mime) : nullptr;
    interaction::EditAction request;
    request.kind = interaction::EditActionKind::Delete;
    return action(request) ? std::move(mime) : nullptr;
}

bool EditorSession::pasteFromMimeData(const QMimeData* mimeData)
{
    if (!mimeData)
        return false;

    const QString imageMime = QString::fromLatin1(interaction::kImageMimeType);
    if (mimeData->hasFormat(imageMime)) {
        const QImage fallback = mimeData->hasImage() ? qvariant_cast<QImage>(mimeData->imageData()) : QImage();
        if (const auto payload = interaction::decodeImagePayload(mimeData->data(imageMime), fallback)) {
            return pasteImage(*payload);
        }
    }

    const QString richTextMime = QString::fromLatin1(interaction::kRichTextMimeType);
    if (mimeData->hasFormat(richTextMime)) {
        if (const auto payload = interaction::decodeRichTextPayload(mimeData->data(richTextMime))) {
            return pasteRichText(*payload);
        }
    }

    if (mimeData->hasImage()) {
        const QImage img = qvariant_cast<QImage>(mimeData->imageData());
        if (!img.isNull()) {
            interaction::ImageClipboardPayload payload;
            payload.image = img;
            payload.placement = data::PlacementMode::Floating;
            return pasteImage(payload);
        }
    }

    if (mimeData->hasText()) {
        interaction::EditAction act;
        act.kind = interaction::EditActionKind::Paste;
        act.text = mimeData->text();
        return action(act);
    }
    return false;
}

bool EditorSession::pasteRichText(const interaction::RichTextClipboardPayload& payload)
{
    if (payload.plainText.isEmpty())
        return false;

    const bool hasSelection = state_.selection && state_.selection->range.start < state_.selection->range.end;
    const auto activeId = hasSelection ? state_.selection->containerId : state_.caret.containerId;
    const auto* content = interaction::findTextContent(snapshot_, activeId);
    if (!content)
        return false;

    const int len = static_cast<int>(content->text.size());
    const int rStart = hasSelection ? qBound(0, state_.selection->range.start, len) : qBound(0, state_.caret.offset, len);
    const int rEnd = hasSelection ? qBound(rStart, state_.selection->range.end, len) : rStart;

    const auto* startPara = paragraphAt(*content, rStart);
    const auto* endPara = paragraphAt(*content, rEnd);
    const bool startParaEmpty = startPara && (startPara->range.start == startPara->range.end);
    const int startParaBegin = startPara ? startPara->range.start : rStart;
    const int endParaEnd = endPara ? endPara->range.end : rEnd;
    const bool replacedWholeSinglePara =
        startPara && endPara && (startPara == endPara) && (rStart == startPara->range.start) && (rEnd == startPara->range.end);

    QString error;
    auto staged = document::Document::fromSnapshot(snapshot_, &error);
    if (!staged) {
        emit editRejected(error);
        return false;
    }

    if (!staged->replaceText(activeId, {rStart, rEnd}, payload.plainText, payload.formatSpans)) {
        emit editRejected(QStringLiteral("无法粘贴富文本内容"));
        return false;
    }

    std::vector<int> segOffsets;
    segOffsets.push_back(rStart);
    for (int idx = 0; idx < payload.plainText.size(); ++idx) {
        if (payload.plainText.at(idx) == QLatin1Char('\n')) {
            segOffsets.push_back(rStart + idx + 1);
        }
    }

    if (payload.paragraphs.size() == segOffsets.size()) {
        const std::size_t segCount = segOffsets.size();
        for (std::size_t i = 0; i < segCount; ++i) {
            const auto& meta = payload.paragraphs[i];
            bool applyMeta = false;
            if (segCount == 1) {
                applyMeta = meta.fullParagraph && (startParaEmpty || replacedWholeSinglePara);
            } else if (i == 0) {
                applyMeta = meta.fullParagraph && (rStart == startParaBegin);
            } else if (i + 1 == segCount) {
                applyMeta = meta.fullParagraph && (rEnd == endParaEnd);
            } else {
                applyMeta = true;
            }
            if (applyMeta) {
                if (!staged->setParagraphFormat(activeId, segOffsets[i], meta.format, meta.defaultStyle) ||
                    !staged->setParagraphRole(activeId, segOffsets[i], meta.role, meta.headingLevel)) {
                    emit editRejected(QStringLiteral("无法恢复粘贴内容的段落格式"));
                    return false;
                }
            }
        }
    }

    recordUndo();
    document_ = std::move(*staged);
    containerSelection_.clear();
    state_.caret.containerId = activeId;
    state_.caret.offset = rStart + static_cast<int>(payload.plainText.size());
    state_.selection.reset();
    state_.selectionAnchor.reset();
    state_.preedit = interaction::PreeditState{};
    state_.desiredCaretX.reset();
    finishEdit();
    return true;
}

bool EditorSession::pasteImage(const interaction::ImageClipboardPayload& payload)
{
    if (payload.image.isNull())
        return false;
    const auto active = document_.queryNode(state_.caret.containerId);
    const bool floating = payload.placement == data::PlacementMode::Floating && active &&
        active->node.type == data::ContainerType::Text && active->parentId == snapshot_.root.id;
    const auto parentId = floating ? active->node.id : snapshot_.root.id;
    auto area = layout_.contentRect;
    if (floating) {
        const auto box = std::find_if(layout_.containers.begin(), layout_.containers.end(),
            [&parentId](const auto& item) { return item.containerId == parentId; });
        if (box == layout_.containers.end())
            return false;
        area = box->contentRect;
        area.setHeight(layout_.contentRect.height());
    }

    auto geometry = payload.geometry;
    if (payload.sourceResourceId.isEmpty())
        geometry.margin = floating ? QMarginsF(8, 6, 8, 6) : QMarginsF(0, 8, 0, 8);
    const auto available = area.marginsRemoved(geometry.margin).marginsRemoved(geometry.padding).size();
    if (available.isEmpty()) {
        emit editRejected(QStringLiteral("正文区域太小，无法粘贴图片"));
        return false;
    }
    auto size = payload.displaySize.isEmpty() ? QSizeF(payload.image.size()) : payload.displaySize;
    const auto limit = payload.displaySize.isEmpty() && floating ? available * 0.4 : available;
    size *= std::min({qreal(1), limit.width() / size.width(), limit.height() / size.height()});
    if (floating) {
        const auto maxX = qMax<qreal>(0, available.width() - size.width());
        const auto x = payload.sourceParentId == parentId ? geometry.position.x() + 12 : maxX;
        const auto y = payload.sourceParentId == parentId ? geometry.position.y() + 12
                                                        : bodyDistance(pagedLayout_, area.top(), state_.caret.rect.top());
        geometry.position = {qBound<qreal>(0, x, maxX), qMax<qreal>(0, y)};
    } else {
        geometry.position = {};
    }

    auto candidate = snapshot_;
    auto resource = payload.sourceResourceId;
    if (resource.isEmpty() || candidate.resources.value(resource) != payload.image) {
        resource = QUuid::createUuid().toString(QUuid::WithoutBraces);
        candidate.resources.insert(resource, payload.image);
    }

    QString error;
    auto staged = document::Document::fromSnapshot(candidate, &error);
    if (!staged) {
        emit editRejected(error);
        return false;
    }
    const auto id = staged->addImage(parentId, resource, size);
    if (!id || !staged->setContainerGeometry(*id, geometry)) {
        emit editRejected(QStringLiteral("无法粘贴图片"));
        return false;
    }
    recordUndo();
    document_ = std::move(*staged);
    containerSelection_.select(*id);
    state_.selection.reset();
    state_.selectionAnchor.reset();
    finishEdit();
    return true;
}

void EditorSession::select(const interaction::Hit& anchor, const interaction::Hit& focus)
{
    if (!anchor.valid() || !focus.valid() || anchor.containerId != focus.containerId)
        return;
    const auto* content = interaction::findTextContent(snapshot_, focus.containerId);
    if (!content)
        return;

    const int start = interaction::alignToGrapheme(content->text, anchor.offset);
    const int end = interaction::alignToGrapheme(content->text, focus.offset);
    auto state = interaction::makeInitialState(snapshot_, layout_, focus.containerId, end);
    if (focus.visualY)
        state.caret.rect = interaction::caretRect(layout_, focus.containerId, end, focus.visualY);
    state.pendingCharStyle = state_.pendingCharStyle;
    if (start != end) {
        state.selection = interaction::makeSelection(layout_, {anchor.containerId, start},
                                                    {focus.containerId, end});
        state.selectionAnchor = start;
    }
    state_ = std::move(state);
    emit changed(false);
}

bool EditorSession::beginSelection(QPointF paperPoint, bool extendSelection)
{
    const auto page = ui::pageAt(pagedLayout_, paperPoint);
    if (!page)
        return false;
    const auto offset = ui::pageOffset(pagedLayout_, *page);
    auto hit = interaction::hitTest(pagedLayout_.pages[*page].textFragments, pagedLayout_.textLayouts,
                                    paperPoint - offset);
    if (!hit.valid())
        return false;
    if (hit.visualY)
        *hit.visualY += offset.y();

    dragAnchor_ = hit;
    if (extendSelection && !state_.caret.containerId.isEmpty()) {
        dragAnchor_ = interaction::Hit{state_.caret.containerId,
                                      state_.selectionAnchor.value_or(state_.caret.offset)};
        return dragSelection(paperPoint);
    }
    select(hit, hit);
    return true;
}

bool EditorSession::dragSelection(QPointF paperPoint)
{
    if (!dragAnchor_)
        return false;
    select(*dragAnchor_, interaction::clampFocus(layout_, *dragAnchor_, paperPoint));
    return true;
}

bool EditorSession::endSelection()
{
    return std::exchange(dragAnchor_, std::nullopt).has_value();
}

bool EditorSession::key(const interaction::KeyInput& key, const QString& clipboardText)
{
    if (state_.caret.containerId.isEmpty() && (!state_.selection || state_.selection->containerId.isEmpty()))
        return false;
    if (key.mods == Qt::NoModifier) {
        std::optional<interaction::InteractionState> next;
        switch (key.key) {
        case Qt::Key_Left:
            next = interaction::tryCrossLeft(state_, snapshot_, layout_);
            break;
        case Qt::Key_Right:
            next = interaction::tryCrossRight(state_, snapshot_, layout_);
            break;
        case Qt::Key_Up:
        case Qt::Key_Down:
            next = interaction::tryCrossVertical(state_, snapshot_, layout_, key.key == Qt::Key_Down);
            break;
        default:
            break;
        }
        if (next) {
            state_ = std::move(*next);
            emit changed(false);
            return true;
        }
    }
    return accept(interaction::applyKey(state_, key, snapshot_, layout_, clipboardText));
}

bool EditorSession::ime(const interaction::ImeInput& ime)
{
    if (state_.caret.containerId.isEmpty() && (!state_.selection || state_.selection->containerId.isEmpty()))
        return false;
    return accept(interaction::applyIme(state_, ime, snapshot_, layout_));
}

bool EditorSession::action(const interaction::EditAction& action)
{
    if (state_.caret.containerId.isEmpty() && (!state_.selection || state_.selection->containerId.isEmpty()))
        return false;
    return accept(interaction::applyAction(state_, action, snapshot_, layout_));
}

bool EditorSession::accept(interaction::InteractionOutput output)
{
    bool layoutChanged = false;
    if (!output.requests.empty()) {
        const auto& first = output.requests.front();
        const bool useStaging = output.requests.size() > 1 ||
            (first.paragraphFormat && (first.role || first.headingLevel));

        // 一次事件的多条请求先在临时文档执行，全部成功才替换当前文档。
        std::optional<document::Document> staged;
        if (useStaging) {
            QString error;
            staged = document::Document::fromSnapshot(snapshot_, &error);
            if (!staged) {
                emit editRejected(error);
                return false;
            }
        }
        auto& target = staged ? *staged : document_;
        for (const auto& request : output.requests) {
            if (!applyRequest(target, snapshot_, request)) {
                emit editRejected(QStringLiteral("容器 %1 的编辑请求无效").arg(request.containerId));
                return false;
            }
        }

        auto snapshot = target.toSnapshot();
        layoutChanged = snapshot.revision != snapshot_.revision;
        if (layoutChanged) {
            recordUndo();
            setLayoutSnapshot(std::move(snapshot));
            if (staged)
                document_ = std::move(*staged);
        }
    }
    state_ = layoutChanged ? interaction::refreshStateGeometry(output.state, layout_)
                           : std::move(output.state);
    emit changed(layoutChanged);
    if (output.clipboardText)
        emit clipboardRequested(*output.clipboardText);
    return true;
}

io::DocxExportResult EditorSession::exportTo(const QString& path) const
{
    return io::exportDocx(snapshot_, pagedLayout_, path);
}

} // namespace editor::app
