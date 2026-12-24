#include "EditorIntegration.h"

#include "CanvasWidget.h"
#include "ContainerHitTest.h"
#include "ContextMenuBuilder.h"
#include "InteractionController.h"
#include "MainWindow.h"
#include "PageCanvasGeometry.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QGuiApplication>
#include <QImageReader>
#include <QInputMethod>
#include <QMessageBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStatusBar>

#include <algorithm>

namespace editor::app {
namespace {

constexpr std::array alignments{data::ParagraphAlignment::Left, data::ParagraphAlignment::Center,
                                data::ParagraphAlignment::Right, data::ParagraphAlignment::Justify};

bool isContainerHit(const interaction::ContainerHitResult& hit)
{
    using interaction::ContainerHitType;
    return hit.isHandle() || hit.type == ContainerHitType::ContainerBorder ||
           hit.type == ContainerHitType::FloatingImage;
}

} // namespace

EditorIntegration::EditorIntegration(MainWindow& window)
    : QObject(&window), window_(window), canvas_(window.canvas()), scroll_(window.scrollArea())
{
    bindActions();
    bindCanvas();
    connect(&session_, &EditorSession::changed, this, &EditorIntegration::refresh);
    connect(&session_, &EditorSession::documentMetaChanged, this, &EditorIntegration::refreshDocumentTitle);
    connect(&session_, &EditorSession::editRejected, this, [this](const QString& reason) {
        window_.statusBar()->showMessage(reason, 8000);
    });
    window_.setCloseHandler([this] {
        cancelGesture();
        QGuiApplication::inputMethod()->commit();
        return confirmDiscardChanges();
    });
    connect(scroll_->horizontalScrollBar(), &QScrollBar::valueChanged, canvas_, &CanvasWidget::refreshInputMethod);
    connect(scroll_->verticalScrollBar(), &QScrollBar::valueChanged, canvas_, &CanvasWidget::refreshInputMethod);
    refresh(true);
    refreshDocumentTitle();
    canvas_->setFocus();
}

EditorIntegration::~EditorIntegration()
{
    window_.setCloseHandler({});
    canvas_->setInputHandlers({});
}

void EditorIntegration::bindCanvas()
{
    CanvasWidget::InputHandlers handlers;
    handlers.press = [this](QPointF point, Qt::KeyboardModifiers mods) {
        return pointerPress(point, mods);
    };
    handlers.move = [this](QPointF point, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods) {
        return pointerMove(point, buttons, mods);
    };
    handlers.release = [this](QPointF point, Qt::KeyboardModifiers mods) {
        return pointerRelease(point, mods);
    };
    handlers.contextMenu = [this](QPointF point, QPoint global) { return showContextMenu(point, global); };
    handlers.key = [this](const interaction::KeyInput& input) { return key(input); };
    handlers.ime = [this](const interaction::ImeInput& input) {
        return session_.containerSelection().empty() && session_.ime(input);
    };
    handlers.focusLost = [this] {
        cancelGesture();
        if (!session_.state().preedit.text.isEmpty())
            runAction(interaction::EditActionKind::CancelPreedit);
    };
    canvas_->setInputHandlers(std::move(handlers));
}

void EditorIntegration::bindActions()
{
    using interaction::EditActionKind;
    const auto& actions = window_.editorActions();
    connect(actions.newDocument, &QAction::triggered, this, [this] {
        cancelGesture();
        QGuiApplication::inputMethod()->commit();
        if (!confirmDiscardChanges()) {
            canvas_->setFocus();
            return;
        }
        QGuiApplication::inputMethod()->reset();
        if (session_.newDocument())
            window_.statusBar()->showMessage(QStringLiteral("已新建文档"), 3000);
        canvas_->setFocus();
    });
    connect(actions.open, &QAction::triggered, this, &EditorIntegration::openFile);
    connect(actions.save, &QAction::triggered, this, [this] { saveFile(false); });
    connect(actions.saveAs, &QAction::triggered, this, [this] { saveFile(true); });
    connect(actions.exportWord, &QAction::triggered, this, &EditorIntegration::exportWord);
    connect(actions.selectAll, &QAction::triggered, this, [this] {
        cancelGesture();
        session_.clearContainerSelection();
        runAction(EditActionKind::SelectAll);
        canvas_->setFocus();
    });
    connect(actions.cut, &QAction::triggered, this, [this] { copyOrCut(true); });
    connect(actions.copy, &QAction::triggered, this, [this] { copyOrCut(false); });
    connect(actions.paste, &QAction::triggered, this, [this] {
        cancelGesture();
        QGuiApplication::inputMethod()->commit();
        session_.pasteFromMimeData(QGuiApplication::clipboard()->mimeData());
        canvas_->setFocus();
    });
    connect(actions.undo, &QAction::triggered, this, [this] {
        cancelGesture();
        QGuiApplication::inputMethod()->reset();
        session_.undo();
        canvas_->setFocus();
    });
    connect(actions.redo, &QAction::triggered, this, [this] {
        cancelGesture();
        QGuiApplication::inputMethod()->reset();
        session_.redo();
        canvas_->setFocus();
    });

    auto* font = window_.fontSelector();
    connect(font, &QComboBox::activated, this, [this, font](int index) {
        const auto family = font->itemText(index);
        if (family.isEmpty())
            return;
        data::TextStyleOverride style;
        style.fontFamily = family;
        setCharStyle(style);
        canvas_->setFocus();
    });
    connect(window_.sizeSelector(), &QDoubleSpinBox::valueChanged, this, [this](double points) {
        // 5 pt 是混合字号的显示值。
        if (points < 6)
            return;
        data::TextStyleOverride style;
        style.fontSizePt = points;
        setCharStyle(style);
    });
    auto* paragraph = window_.paragraphSelector();
    connect(paragraph, &QComboBox::activated, this, [this, paragraph](int index) {
        setParagraphRole(paragraph->itemData(index).toInt());
        canvas_->setFocus();
    });

    const auto bindToggle = [this](QAction* action, std::optional<bool> data::TextStyleOverride::* field) {
        connect(action, &QAction::triggered, this, [this, field](bool checked) {
            data::TextStyleOverride style;
            style.*field = checked;
            setCharStyle(style);
            canvas_->setFocus();
        });
    };
    bindToggle(actions.bold, &data::TextStyleOverride::bold);
    bindToggle(actions.italic, &data::TextStyleOverride::italic);
    bindToggle(actions.underline, &data::TextStyleOverride::underline);
    for (std::size_t i = 0; i < alignments.size(); ++i) {
        connect(actions.alignment[i], &QAction::triggered, this, [this, i] {
            session_.setParagraphAlignment(alignments[i]);
            canvas_->setFocus();
        });
    }
    connect(actions.color, &QAction::triggered, this, [this] {
        const auto chosen = QColorDialog::getColor(session_.currentStyle().color, &window_, QStringLiteral("文字颜色"));
        if (chosen.isValid()) {
            data::TextStyleOverride style;
            style.color = chosen;
            setCharStyle(style);
        }
        canvas_->setFocus();
    });
    connect(actions.insertImage, &QAction::triggered, this, [this] { insertImage(data::PlacementMode::Flow); });
    connect(actions.insertFloatingImage, &QAction::triggered, this, [this] {
        insertImage(data::PlacementMode::Floating);
    });
}

void EditorIntegration::runAction(interaction::EditActionKind kind)
{
    interaction::EditAction request;
    request.kind = kind;
    session_.action(request);
}

void EditorIntegration::copyOrCut(bool cut)
{
    cancelGesture();
    if (cut && !session_.state().preedit.text.isEmpty())
        QGuiApplication::inputMethod()->commit();
    if (auto mime = cut ? session_.cutSelection() : session_.copySelection())
        QGuiApplication::clipboard()->setMimeData(mime.release());
    canvas_->setFocus();
}

void EditorIntegration::refresh(bool layoutChanged)
{
    if (layoutChanged)
        window_.updateLayoutData(session_.displaySnapshot(), session_.displayLayout(), &session_.displayPagedLayout());
    refreshContainerFeedback();
    const auto& state = session_.state();
    canvas_->setEditorState(state, session_.currentStyle());
    const bool hasTextCaret = session_.containerSelection().empty() && !state.caret.containerId.isEmpty();
    window_.showCaretOffset(hasTextCaret ? std::optional<int>(state.caret.offset) : std::nullopt);
    refreshToolbar();
    refreshDocumentTitle();
    if (const auto rect = canvas_->caretRectInWidget(); canvas_->hasFocus() && rect.isValid()) {
        const auto point = rect.center().toPoint();
        scroll_->ensureVisible(point.x(), point.y(), 16, 16);
    }
    canvas_->refreshInputMethod();
}

void EditorIntegration::refreshToolbar()
{
    const auto& actions = window_.editorActions();
    const bool editingText = session_.containerSelection().empty() && !session_.state().caret.containerId.isEmpty();
    auto* font = window_.fontSelector();
    auto* size = window_.sizeSelector();
    auto* paragraph = window_.paragraphSelector();
    const QSignalBlocker fontBlocker(font);
    const QSignalBlocker sizeBlocker(size);
    const QSignalBlocker paragraphBlocker(paragraph);

    font->setEnabled(editingText);
    size->setEnabled(editingText);
    paragraph->setEnabled(editingText);
    for (auto* action : {actions.bold, actions.italic, actions.underline, actions.color})
        action->setEnabled(editingText);
    for (auto* action : actions.alignment)
        action->setEnabled(editingText);
    actions.undo->setEnabled(session_.canUndo());
    actions.redo->setEnabled(session_.canRedo());

    if (!editingText)
        return;

    const auto style = session_.currentStyle();
    const auto selection = session_.currentSelectionStyle();
    if (session_.state().selection && selection.valid) {
        if (selection.fontFamily)
            font->setCurrentFont(QFont(*selection.fontFamily));
        else
            font->setCurrentIndex(-1);
        size->setValue(selection.fontSizePt.value_or(size->minimum()));
        actions.bold->setChecked(selection.bold.value_or(false));
        actions.italic->setChecked(selection.italic.value_or(false));
        actions.underline->setChecked(selection.underline.value_or(false));
    } else {
        font->setCurrentFont(QFont(style.fontFamily));
        size->setValue(style.fontSizePt);
        actions.bold->setChecked(style.bold);
        actions.italic->setChecked(style.italic);
        actions.underline->setChecked(style.underline);
    }

    const auto paragraphs = session_.currentParagraphSummary();
    int levelIndex = -1;
    if (paragraphs.role == data::ParagraphRole::Body)
        levelIndex = paragraph->findData(0);
    else if (paragraphs.role == data::ParagraphRole::Title)
        levelIndex = paragraph->findData(-1);
    else if (paragraphs.role == data::ParagraphRole::Heading && paragraphs.headingLevel)
        levelIndex = paragraph->findData(*paragraphs.headingLevel);
    paragraph->setCurrentIndex(levelIndex);
    for (std::size_t i = 0; i < alignments.size(); ++i)
        actions.alignment[i]->setChecked(paragraphs.alignment == alignments[i]);
}

void EditorIntegration::refreshContainerFeedback()
{
    canvas_->setContainerFeedback(session_.containerSelection(), hovered_, dragPlan_);
}

bool EditorIntegration::pointerPress(QPointF paperPoint, Qt::KeyboardModifiers modifiers)
{
    cancelGesture();
    const auto page = ui::pageAt(session_.pagedLayout(), paperPoint);
    if (!page)
        return false;
    if (!session_.state().preedit.text.isEmpty())
        QGuiApplication::inputMethod()->commit();

    using interaction::ContainerHitType;
    const auto& layout = session_.layout();
    const auto& snapshot = session_.snapshot();
    const auto hit = interaction::hitTestScene(paperPoint, layout, snapshot,
                                                session_.containerSelection(), canvas_->zoom());
    if (hit.type == ContainerHitType::TextFragment) {
        session_.clearContainerSelection();
        return session_.beginSelection(paperPoint, modifiers.testFlag(Qt::ShiftModifier));
    }
    if (!isContainerHit(hit)) {
        if (hit.type == ContainerHitType::GroupBlankArea) {
            session_.selectContainer(hit.containerId, modifiers.testFlag(Qt::ControlModifier));
            return true;
        }
        session_.clearContainerSelection();
        if (hit.type == ContainerHitType::PageBlankArea)
            return session_.beginSelection(paperPoint, modifiers.testFlag(Qt::ShiftModifier));
        return false;
    }

    if (modifiers.testFlag(Qt::ControlModifier)) {
        session_.selectContainer(hit.containerId, true);
        return true;
    }
    const auto paper = ui::canvasPageRect(session_.pagedLayout(), *page);
    const auto findBox = [&layout, &paper](const data::ContainerId& id) -> const data::ContainerLayout* {
        const auto it = std::find_if(layout.containers.begin(), layout.containers.end(),
            [&id, &paper](const auto& box) { return box.containerId == id && paper.intersects(box.rect); });
        return it == layout.containers.end() ? nullptr : &*it;
    };
    const auto* box = findBox(hit.containerId);
    if (!box)
        return false;
    const auto* parent = findBox(box->parentId);
    const auto node = session_.queryNode(hit.containerId);
    if (!node)
        return false;

    auto dragHit = hit;
    dragHit.parentId = node->parentId.value_or(snapshot.root.id);
    const auto& pages = session_.pagedLayout();
    const auto content = pages.pages[*page].contentRect.translated(ui::pageOffset(pages, *page));
    drag_ = ContainerDrag{dragHit, paperPoint, box->rect, parent ? parent->contentRect : content,
                          node->node.type, node->node.geometry, node->node.image.displaySize,
                          node->node.placement, *page, snapshot.revision};
    session_.selectContainer(hit.containerId);
    return true;
}

bool EditorIntegration::pointerMove(QPointF paperPoint, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers)
{
    using interaction::ContainerDragEngine;
    using interaction::ContainerHitType;
    if (!buttons.testFlag(Qt::LeftButton)) {
        const auto hit = ui::pageAt(session_.pagedLayout(), paperPoint)
            ? interaction::hitTestScene(paperPoint, session_.layout(), session_.snapshot(),
                                        session_.containerSelection(), canvas_->zoom())
            : interaction::ContainerHitResult{};
        const auto hovered = isContainerHit(hit) ? hit.containerId : data::ContainerId{};
        if (hovered_ != hovered) {
            hovered_ = hovered;
            canvas_->setCursor(hovered_.isEmpty() ? Qt::IBeamCursor : Qt::ArrowCursor);
            refreshContainerFeedback();
        }
        return false;
    }
    if (!drag_)
        return session_.dragSelection(paperPoint);
    if (drag_->revision != session_.snapshot().revision) {
        cancelGesture();
        return true;
    }

    auto& drag = *drag_;
    const auto delta = paperPoint - drag.start;
    const qreal zoom = canvas_->zoom();
    if (!drag.moved && delta.manhattanLength() * zoom < QApplication::startDragDistance())
        return true;
    drag.moved = true;
    const auto& id = drag.hit.containerId;
    const auto& snapshot = session_.snapshot();
    const auto& pages = session_.pagedLayout();
    const auto targetPage = ui::pageAt(pages, paperPoint);
    if (!targetPage) {
        dragPlan_.reset();
        session_.cancelDrag();
        refreshContainerFeedback();
        return true;
    }
    const bool inPlace = drag.hit.isHandle() || drag.placement == data::PlacementMode::Floating;
    const auto pageIndex = inPlace ? drag.page : *targetPage;
    const auto& scene = session_.layout();
    data::LayoutResult pageContext;
    if (pages.pages.size() > 1) {
        pageContext.pageRect = ui::canvasPageRect(pages, pageIndex);
        pageContext.contentRect = pages.pages[pageIndex].contentRect.translated(ui::pageOffset(pages, pageIndex));
        pageContext.containers = scene.containers;
        pageContext.images = scene.images;
        std::stable_partition(pageContext.containers.begin(), pageContext.containers.end(),
            [&pageContext](const auto& box) { return pageContext.pageRect.intersects(box.rect); });
    }
    const auto& layout = pages.pages.size() > 1 ? pageContext : scene;
    auto geometry = drag.geometry;
    if (drag.type == data::ContainerType::Image) {
        if (drag.hit.isHandle()) {
            const auto handle = drag.hit.type;
            const bool corner = handle == ContainerHitType::ResizeHandleTopLeft ||
                                handle == ContainerHitType::ResizeHandleTopRight ||
                                handle == ContainerHitType::ResizeHandleBottomLeft ||
                                handle == ContainerHitType::ResizeHandleBottomRight;
            const bool keepAspectRatio = corner != modifiers.testFlag(Qt::ShiftModifier);
            dragPlan_ = ContainerDragEngine::planImageResize(id, drag.hit.type, drag.rect, drag.imageSize,
                geometry, delta, drag.parentContent, layout, keepAspectRatio, zoom);
        } else {
            dragPlan_ = ContainerDragEngine::planImageMove(id, drag.hit.parentId, drag.rect, delta,
                                                          paperPoint, layout, snapshot, zoom);
        }
    } else if (drag.hit.isHandle()) {
        dragPlan_ = ContainerDragEngine::planResizeWidth(id, drag.hit.type == ContainerHitType::ResizeHandleLeft,
            drag.rect, delta, drag.parentContent, layout, snapshot, zoom);
        geometry.width = dragPlan_->targetRect.width();
    } else {
        dragPlan_ = ContainerDragEngine::planContainerMove(id, drag.type, drag.rect, delta,
                                                           paperPoint, layout, snapshot, zoom);
    }
    if (dragPlan_->isValid && drag.placement == data::PlacementMode::Floating && pages.pages.size() > 1) {
        const auto moveY = dragPlan_->targetRect.top() - drag.rect.top();
        dragPlan_->localPosition.setY(qMax<qreal>(0, drag.geometry.position.y() + moveY));
    }
    if (!session_.previewDrag(id, *dragPlan_, geometry))
        refreshContainerFeedback();
    return true;
}

bool EditorIntegration::pointerRelease(QPointF paperPoint, Qt::KeyboardModifiers modifiers)
{
    if (!drag_)
        return session_.endSelection();

    pointerMove(paperPoint, Qt::LeftButton, modifiers);
    drag_.reset();
    dragPlan_.reset();
    session_.commitDrag();
    refreshContainerFeedback();
    return true;
}

void EditorIntegration::cancelGesture()
{
    drag_.reset();
    dragPlan_.reset();
    session_.endSelection();
    session_.cancelDrag();
    refreshContainerFeedback();
}

bool EditorIntegration::key(const interaction::KeyInput& input)
{
    if (input.key == Qt::Key_Escape) {
        if (drag_) {
            cancelGesture();
            return true;
        }
        if (!session_.containerSelection().empty()) {
            session_.clearContainerSelection();
            return true;
        }
        if (!session_.state().preedit.text.isEmpty())
            QGuiApplication::inputMethod()->reset();
    }
    if (!session_.containerSelection().empty()) {
        if (input.key == Qt::Key_Delete || input.key == Qt::Key_Backspace)
            return session_.removeSelectedContainers();
        return false;
    }
    return session_.key(input, {});
}

bool EditorIntegration::showContextMenu(QPointF paperPoint, QPoint globalPosition)
{
    cancelGesture();
    if (!ui::pageAt(session_.pagedLayout(), paperPoint))
        return false;
    if (!session_.state().preedit.text.isEmpty())
        QGuiApplication::inputMethod()->commit();

    const auto hit = interaction::hitTestScene(paperPoint, session_.layout(), session_.snapshot(),
                                                session_.containerSelection(), canvas_->zoom());
    if ((isContainerHit(hit) || hit.type == interaction::ContainerHitType::GroupBlankArea) &&
        !session_.containerSelection().isSelected(hit.containerId))
        session_.selectContainer(hit.containerId);
    else if (hit.type == interaction::ContainerHitType::TextFragment ||
             hit.type == interaction::ContainerHitType::PageBlankArea)
        session_.clearContainerSelection();

    const auto& actions = window_.editorActions();
    editor::ui::ContextMenuCallbacks callbacks;
    callbacks.onAddText = [this](const auto& parent) { session_.addContainer(data::ContainerType::Text, parent); };
    callbacks.onAddGroup = [this](const auto& parent) { session_.addContainer(data::ContainerType::Group, parent); };
    callbacks.onDeleteSelected = [this] { session_.removeSelectedContainers(); };
    callbacks.onCut = [action = actions.cut] { action->trigger(); };
    callbacks.onCopy = [action = actions.copy] { action->trigger(); };
    callbacks.onPaste = [action = actions.paste] { action->trigger(); };
    callbacks.onUndo = [action = actions.undo] { action->trigger(); };
    callbacks.onRedo = [action = actions.redo] { action->trigger(); };
    contextMenu_ = editor::ui::ContextMenuBuilder::buildMenu(hit, session_.containerSelection(), callbacks,
                                                           session_.canUndo(), session_.canRedo(), canvas_);
    contextMenu_->popup(globalPosition);
    return true;
}

void EditorIntegration::setCharStyle(const data::TextStyleOverride& style)
{
    interaction::EditAction action;
    action.kind = interaction::EditActionKind::SetCharFormat;
    action.charStyle = style;
    session_.action(action);
}

void EditorIntegration::setParagraphRole(int level)
{
    interaction::EditAction action;
    action.kind = interaction::EditActionKind::SetParagraphFormat;
    if (level > 0) {
        action.role = data::ParagraphRole::Heading;
        action.headingLevel = level;
    } else {
        action.role = level == 0 ? data::ParagraphRole::Body : data::ParagraphRole::Title;
    }
    session_.action(action);
}

void EditorIntegration::insertImage(data::PlacementMode placement)
{
    cancelGesture();
    QGuiApplication::inputMethod()->commit();
    QStringList patterns;
    for (const auto& format : QImageReader::supportedImageFormats())
        patterns.push_back(QStringLiteral("*.%1").arg(QString::fromLatin1(format)));
    const auto path = QFileDialog::getOpenFileName(&window_, QStringLiteral("插入图片"), {},
        QStringLiteral("图片 (%1)").arg(patterns.join(QLatin1Char(' '))));
    canvas_->setFocus();
    if (path.isEmpty())
        return;

    const auto id = session_.insertImage(path, placement);
    if (!id)
        return;
    const auto& images = session_.layout().images;
    const auto image = std::find_if(images.begin(), images.end(),
        [&id](const auto& item) { return item.containerId == *id; });
    if (image != images.end()) {
        const auto point = canvas_->paperToWidget(image->rect.topLeft()).toPoint();
        scroll_->ensureVisible(point.x(), point.y(), 24, 24);
    }
    window_.statusBar()->showMessage(QStringLiteral("已插入图片"), 3000);
}

void EditorIntegration::refreshDocumentTitle()
{
    const QString path = session_.currentFilePath();
    const QString title = path.isEmpty() ? QString() : QFileInfo(path).fileName();
    window_.setDocumentTitleText(title, session_.isDirty());
}

bool EditorIntegration::confirmDiscardChanges()
{
    if (!session_.isDirty())
        return true;
    const QString name = session_.currentFilePath().isEmpty()
        ? QStringLiteral("未命名文档")
        : QFileInfo(session_.currentFilePath()).fileName();
    const auto choice = QMessageBox::question(
        &window_,
        QStringLiteral("未保存的更改"),
        QStringLiteral("“%1”有未保存的更改，是否先保存？").arg(name),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Save)
        return saveFile(false);
    return true;
}

void EditorIntegration::openFile()
{
    cancelGesture();
    QGuiApplication::inputMethod()->commit();
    if (!confirmDiscardChanges()) {
        canvas_->setFocus();
        return;
    }
    const QString path = QFileDialog::getOpenFileName(
        &window_,
        QStringLiteral("打开文档"),
        lastDirectory_,
        QStringLiteral("文档工程 (*.qdoc);;所有文件 (*)"));
    canvas_->setFocus();
    if (path.isEmpty())
        return;
    lastDirectory_ = QFileInfo(path).absolutePath();
    QGuiApplication::inputMethod()->reset();
    const auto result = session_.openFile(path);
    if (result.ok())
        window_.statusBar()->showMessage(QStringLiteral("已打开 %1").arg(path), 5000);
    else
        window_.statusBar()->showMessage(QStringLiteral("打开失败　%1").arg(result.errorMessage), 10000);
    canvas_->setFocus();
}

bool EditorIntegration::saveFile(bool forceSaveAs)
{
    cancelGesture();
    QGuiApplication::inputMethod()->commit();
    QString path = session_.currentFilePath();
    if (forceSaveAs || path.isEmpty()) {
        const QString defaultPath = path.isEmpty()
            ? (lastDirectory_.isEmpty() ? QStringLiteral("文档.qdoc") : lastDirectory_ + QStringLiteral("/文档.qdoc"))
            : path;
        QFileDialog dialog(&window_, forceSaveAs ? QStringLiteral("另存为") : QStringLiteral("保存文档"),
                           defaultPath, QStringLiteral("文档工程 (*.qdoc)"));
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setDefaultSuffix(QStringLiteral("qdoc"));
        if (dialog.exec() != QDialog::Accepted) {
            canvas_->setFocus();
            return false;
        }
        path = dialog.selectedFiles().value(0);
        if (path.isEmpty()) {
            canvas_->setFocus();
            return false;
        }
        lastDirectory_ = QFileInfo(path).absolutePath();
    }
    const auto result = session_.saveAs(path);
    if (result.ok()) {
        window_.statusBar()->showMessage(QStringLiteral("已保存 %1").arg(path), 5000);
    } else {
        window_.statusBar()->showMessage(QStringLiteral("保存失败　%1").arg(result.errorMessage), 10000);
    }
    canvas_->setFocus();
    return result.ok();
}

void EditorIntegration::exportWord()
{
    cancelGesture();
    QGuiApplication::inputMethod()->commit();
    QFileDialog dialog(&window_, QStringLiteral("导出 Word"), QStringLiteral("文档.docx"),
                       QStringLiteral("Word 文档 (*.docx)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("docx"));
    if (dialog.exec() != QDialog::Accepted)
        return;

    const auto path = dialog.selectedFiles().value(0);
    const auto result = session_.exportTo(path);
    if (result.ok()) {
        window_.statusBar()->showMessage(QStringLiteral("已导出 %1").arg(path), 5000);
    } else {
        auto message = QStringLiteral("导出失败　%1").arg(result.errorMessage);
        if (!result.containerId.isEmpty())
            message += QStringLiteral("（容器 %1）").arg(result.containerId);
        window_.statusBar()->showMessage(message, 10000);
    }
    canvas_->setFocus();
}

} // namespace editor::app
