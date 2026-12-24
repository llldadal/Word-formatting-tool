#include "CanvasWidget.h"

#include "ContainerOverlay.h"
#include "HitTest.h"
#include "PageCanvasGeometry.h"
#include "InteractionController.h"
#include "Selection.h"
#include "TextBoundary.h"
#include "Theme.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QFontMetricsF>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QStyleHints>
#include <QTextLayout>
#include <QTextLine>
#include <QWheelEvent>
#include <cmath>

using namespace editor::data;
namespace theme = editor::ui::theme;

CanvasWidget::CanvasWidget(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMouseTracking(true);
    setCursor(Qt::IBeamCursor);

    rebuildGeometry();

    m_blinkTimer.setInterval(530);
    connect(&m_blinkTimer, &QTimer::timeout, this, [this]() {
        m_caretVisible = !m_caretVisible;
        emit caretBlinkChanged(m_caretVisible);
        update(caretRectInWidget().toAlignedRect().adjusted(-2, -2, 2, 2));
    });
}

void CanvasWidget::setDocumentData(const DocumentSnapshot& snapshot, const LayoutResult& result,
                                   const editor::layout::v02::PagedLayoutResult* pages)
{
    Q_ASSERT(!pages || pages->documentRevision == snapshot.revision);
    m_snapshot = snapshot;
    m_result = result;
    m_paged = pages ? *pages : editor::layout::v02::PagedLayoutResult{};
    rebuildGeometry();
    update();
}

int CanvasWidget::pageCount() const
{
    return qMax(1, static_cast<int>(m_paged.pages.size()));
}

int CanvasWidget::pageNumberNear(qreal paperY) const
{
    if (m_paged.pages.size() < 2)
        return 1;
    const auto stride = editor::ui::pageOffset(m_paged, 1).y();
    const qreal page = std::floor((paperY + editor::ui::pageGap / 2) / stride);
    return static_cast<int>(qBound<qreal>(0, page, pageCount() - 1)) + 1;
}

void CanvasWidget::setInputHandlers(InputHandlers handlers)
{
    m_input = std::move(handlers);
}

void CanvasWidget::setEditorState(const editor::interaction::InteractionState& state,
                                  const TextStyle& style)
{
    m_editorState = state;
    m_editorStyle = style;
    setCaretBlinking(hasFocus() && caretOnPaper().isValid() && state.preedit.text.isEmpty());
    update();
}

void CanvasWidget::refreshInputMethod()
{
    if (hasFocus())
        QGuiApplication::inputMethod()->update(Qt::ImQueryInput | Qt::ImAnchorRectangle);
}

void CanvasWidget::setContainerFeedback(const editor::interaction::ContainerSelectionState& selection,
                                        const ContainerId& hovered,
                                        const std::optional<editor::interaction::DragDropPlan>& plan)
{
    m_containerSelection = selection;
    m_hoveredContainer = hovered;
    m_dragPlan = plan;
    update();
}

void CanvasWidget::setZoom(qreal zoom)
{
    zoom = qBound(0.25, zoom, 4.0);
    if (qFuzzyCompare(zoom, m_zoom)) {
        return;
    }
    m_zoom = zoom;
    rebuildGeometry();
    update();
    emit zoomChanged(m_zoom);
}

void CanvasWidget::setShowLayoutBoxes(bool show)
{
    m_showBoxes = show;
    update();
}

QPointF CanvasWidget::paperToWidget(const QPointF& paperPoint) const
{
    return m_origin + paperPoint * m_zoom;
}

QPointF CanvasWidget::widgetToPaper(const QPointF& widgetPoint) const
{
    return (widgetPoint - m_origin) / m_zoom;
}

QRectF CanvasWidget::rectToWidget(const QRectF& paperRect) const
{
    if (!paperRect.isValid())
        return {};
    return {paperToWidget(paperRect.topLeft()), paperRect.size() * m_zoom};
}

QFont CanvasWidget::preeditFont() const
{
    QFont font(m_editorStyle.fontFamily);
    font.setPixelSize(qMax(1, qRound(m_editorStyle.fontSizePt * DocumentUnitsPerInch / 72)));
    font.setBold(m_editorStyle.bold);
    font.setItalic(m_editorStyle.italic);
    return font;
}

QRectF CanvasWidget::caretOnPaper() const
{
    if (!m_containerSelection.empty())
        return {};
    const auto& preedit = m_editorState.preedit;
    if (preedit.text.isEmpty() || !preedit.rect.isValid())
        return m_editorState.caret.rect;
    auto rect = preedit.rect;
    const QFontMetricsF metrics(preeditFont());
    rect.translate(metrics.horizontalAdvance(preedit.text.left(preedit.cursorInPreedit)), 0);
    rect.setHeight(qMax(rect.height(), metrics.height()));
    return rect;
}

QRectF CanvasWidget::caretRectInWidget() const
{
    return rectToWidget(caretOnPaper());
}

void CanvasWidget::resetCaretBlink()
{
    const bool wasVisible = m_caretVisible;
    m_caretVisible = true;
    int flashMs = 1060;
    if (const QStyleHints* hints = QGuiApplication::styleHints()) {
        flashMs = hints->cursorFlashTime();
    }
    if (flashMs > 0) {
        m_blinkTimer.start(qMax(150, flashMs / 2));
    } else {
        m_blinkTimer.stop();
    }
    if (!wasVisible) {
        emit caretBlinkChanged(true);
    }
    update(caretRectInWidget().toAlignedRect().adjusted(-2, -2, 2, 2));
}

void CanvasWidget::setCaretBlinking(bool active)
{
    if (active) {
        resetCaretBlink();
        return;
    }
    m_blinkTimer.stop();
    if (!m_caretVisible) {
        m_caretVisible = true;
        emit caretBlinkChanged(true);
    }
}

QRectF CanvasWidget::contentAreaInPaper() const
{
    const QRectF page = m_result.pageRect.isValid()
        ? m_result.pageRect
        : QRectF(0, 0, kFallbackPaperWidth, kFallbackPaperHeight);

    QRectF area = m_result.pageRect;
    if (m_result.layoutBounds.isValid()) {
        area = area.united(m_result.layoutBounds);
    }
    if (!area.isValid()) {
        area = page;
    }

    const qreal sanity = 4.0 * qMax(page.width(), page.height());
    const bool finite = std::isfinite(area.left()) && std::isfinite(area.top())
        && std::isfinite(area.width()) && std::isfinite(area.height());
    if (!finite || qAbs(area.left()) > sanity || qAbs(area.top()) > sanity) {
        area = page;
    }
    return area;
}

qreal CanvasWidget::zoomToFitWidth(qreal viewportWidthInWidget) const
{
    const qreal available = viewportWidthInWidget - 2 * kCanvasMargin;
    const qreal areaWidth = contentAreaInPaper().width();
    if (available <= 0.0 || areaWidth <= 0.0) {
        return m_zoom;
    }
    return available / areaWidth;
}

void CanvasWidget::rebuildGeometry()
{
    const QRectF area = contentAreaInPaper();

    m_origin = QPointF(-area.left() * m_zoom + kCanvasMargin,
                       -area.top() * m_zoom + kCanvasMargin);

    const qreal maxExtent = static_cast<qreal>(QWIDGETSIZE_MAX) - 2 * kCanvasMargin;
    const int contentWidth = qMax(static_cast<int>(
        qMin<qreal>(std::ceil(area.width() * m_zoom), maxExtent)), 120);
    const int contentHeight = qMax(static_cast<int>(
        qMin<qreal>(std::ceil(area.height() * m_zoom), maxExtent)), 120);
    setFixedSize(contentWidth + 2 * kCanvasMargin, contentHeight + 2 * kCanvasMargin);
}

void CanvasWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    // 先在关闭抗锯齿的情况下填充背景并略微外扩，避免非整数 DPI 下滚动条带接缝残留。
    painter.fillRect(event->rect().adjusted(-2, -2, 2, 2), theme::Canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (m_result.documentRevision != m_snapshot.revision)
        return;

    if (m_paged.pages.empty()) {
        paintPaper(painter, m_result.pageRect);
        painter.save();
        painter.translate(m_origin);
        painter.scale(m_zoom, m_zoom);
        paintContent(painter, m_result.textFragments, m_result.images);
        if (m_showBoxes)
            paintLayoutBoxes(painter, m_result.containers, m_result.textFragments,
                             m_result.images, m_result.layoutBounds);
        paintOverflowMark(painter, m_result.pageRect, m_result.layoutBounds);
        painter.restore();
    } else {
        paintPaged(painter, *event);
    }

    painter.save();
    painter.translate(m_origin);
    painter.scale(m_zoom, m_zoom);
    paintSelectionAndCaret(painter);
    paintContainerFeedback(painter);
    painter.restore();
}

void CanvasWidget::paintPaper(QPainter& painter, const QRectF& paper) const
{
    const auto page = rectToWidget(paper);
    if (!page.isValid())
        return;
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(16, 24, 40, 10));
    painter.drawRoundedRect(page.adjusted(-4, 2, 4, 10), 6, 6);
    painter.setBrush(QColor(16, 24, 40, 14));
    painter.drawRoundedRect(page.adjusted(-1, 0, 1, 2), 3, 3);
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(page, 2, 2);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 18), 1));
    painter.drawRoundedRect(page, 2, 2);
}

void CanvasWidget::paintPaged(QPainter& painter, const QPaintEvent& event) const
{
    for (std::size_t index = 0; index < m_paged.pages.size(); ++index) {
        const auto& page = m_paged.pages[index];
        const auto offset = editor::ui::pageOffset(m_paged, index);
        const auto paper = editor::ui::canvasPageRect(m_paged, index);
        const auto shadow = rectToWidget(paper).adjusted(-4, 0, 4, 10);
        auto bounds = shadow.united(rectToWidget(page.layoutBounds.translated(offset)));
        bounds.adjust(-2, -2, 2, 2);
        if (!event.region().intersects(bounds.toAlignedRect()))
            continue;

        paintPaper(painter, paper);
        painter.save();
        painter.translate(paperToWidget(offset));
        painter.scale(m_zoom, m_zoom);
        paintContent(painter, page.textFragments, page.images);
        if (m_showBoxes)
            paintLayoutBoxes(painter, page.containers, page.textFragments, page.images, page.layoutBounds);
        paintOverflowMark(painter, page.pageRect, page.layoutBounds);
        painter.restore();
    }
}

void CanvasWidget::paintContent(QPainter& painter, const std::vector<TextFragment>& fragments,
                                const std::vector<ImageLayout>& images) const
{
    painter.setPen(theme::Ink);
    for (const TextFragment& fragment : fragments) {
        if (fragment.layoutIndex < 0
            || static_cast<size_t>(fragment.layoutIndex) >= m_result.textLayouts.size()) {
            continue;
        }
        const QTextLayout* layout = m_result.textLayouts[static_cast<size_t>(fragment.layoutIndex)].get();
        if (!layout) {
            continue;
        }
        if (fragment.lineIndex < 0 || fragment.lineIndex >= layout->lineCount()) {
            continue;
        }
        const QTextLine line = layout->lineAt(fragment.lineIndex);
        if (!line.isValid()) {
            continue;
        }
        if (!fragment.rect.isValid()) {
            continue;
        }

        painter.save();
        QRectF clip = fragment.rect;
        const int from = line.textStart();
        const int to = from + qMin(line.textLength(), fragment.sourceRange.end - fragment.sourceRange.start);
        if (to > from) {
            const qreal displacement = fragment.rect.left() - line.x();
            const qreal glyphLeft = displacement + line.cursorToX(from);
            const qreal glyphRight = displacement + line.cursorToX(to);
            clip = clip.united(QRectF(glyphLeft, fragment.rect.top(),
                                      qMax(0.0, glyphRight - glyphLeft), fragment.rect.height()));
        }
        painter.setClipRect(clip);
        line.draw(&painter, fragment.rect.topLeft() - layout->position() - line.position());
        painter.restore();
    }

    for (const ImageLayout& imageLayout : images) {
        if (!imageLayout.rect.isValid()) {
            continue;
        }
        const auto resource = m_snapshot.resources.constFind(imageLayout.resourceId);
        if (resource == m_snapshot.resources.constEnd() || resource->isNull()) {
            continue;
        }
        const QRectF source = imageLayout.sourceRect.intersected(QRectF(0.0, 0.0, resource->width(), resource->height()));
        if (source.isEmpty()) {
            continue;
        }
        painter.drawImage(imageLayout.rect, *resource, source);
    }
}

void CanvasWidget::paintSelectionAndCaret(QPainter& painter) const
{
    const auto& state = m_editorState;
    if (state.selection) {
        for (const auto& rect : state.selection->rects)
            painter.fillRect(rect, theme::Selection);
    }
    if (!hasFocus() || !m_containerSelection.empty())
        return;

    const auto& preedit = state.preedit;
    if (!preedit.text.isEmpty() && preedit.rect.isValid()) {
        const auto font = preeditFont();
        const QFontMetricsF metrics(font);
        const QRectF box(preedit.rect.topLeft(), QSizeF(metrics.horizontalAdvance(preedit.text),
                                                       qMax(preedit.rect.height(), metrics.height())));
        painter.fillRect(box, theme::Preedit);
        painter.setFont(font);
        painter.setPen(m_editorStyle.color);
        const qreal baseline = box.center().y() + (metrics.ascent() - metrics.descent()) / 2;
        painter.drawText(QPointF(box.left(), baseline), preedit.text);
        painter.drawLine(box.bottomLeft(), box.bottomRight());
    }
    const auto caret = caretOnPaper();
    if (m_caretVisible && caret.isValid()) {
        painter.setPen(QPen(theme::Ink, 1 / m_zoom));
        painter.drawLine(caret.topLeft(), caret.bottomLeft());
    }
}

void CanvasWidget::paintContainerFeedback(QPainter& painter) const
{
    using editor::ui::ContainerOverlay;
    ContainerOverlay::paintEmptyPlaceholder(painter, m_result, m_zoom);
    if (!m_hoveredContainer.isEmpty() && !m_containerSelection.isSelected(m_hoveredContainer))
        ContainerOverlay::paintHoverBorder(painter, m_hoveredContainer, m_result, m_zoom);
    ContainerOverlay::paintSelection(painter, m_containerSelection, m_result, m_zoom, &m_snapshot);
    if (!m_dragPlan)
        return;
    const auto& plan = *m_dragPlan;
    painter.save();
    const auto color = plan.isValid ? theme::Accent : theme::Warning;
    painter.setPen(QPen(color, 1.4 / m_zoom, Qt::DashLine));
    if (plan.targetRect.isValid())
        painter.drawRect(plan.targetRect);
    if (plan.isValid) {
        if (plan.targetParentHighlightRect.isValid())
            painter.drawRect(plan.targetParentHighlightRect);
        if (plan.insertionIndicator)
            painter.drawLine(*plan.insertionIndicator);
        for (const auto& guide : plan.guidelines) {
            painter.setPen(QPen(guide.color, 1 / m_zoom));
            if (guide.orientation == editor::interaction::GuidelineOrientation::Horizontal)
                painter.drawLine(QLineF(guide.start, guide.position, guide.end, guide.position));
            else
                painter.drawLine(QLineF(guide.position, guide.start, guide.position, guide.end));
        }
    }
    painter.restore();
}

void CanvasWidget::paintLayoutBoxes(QPainter& painter, const std::vector<ContainerLayout>& containers,
                                    const std::vector<TextFragment>& fragments,
                                    const std::vector<ImageLayout>& images, const QRectF& bounds) const
{
    painter.save();
    painter.setBrush(Qt::NoBrush);

    painter.setPen(QPen(theme::BoxContainer, qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ContainerLayout& layout : containers) {
        painter.drawRect(layout.rect);
    }

    painter.setPen(QPen(theme::BoxFragment, qMax(0.8 / m_zoom, 0.4), Qt::DotLine));
    for (const TextFragment& fragment : fragments) {
        painter.drawRect(fragment.rect);
    }

    painter.setPen(QPen(theme::BoxBounds, qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ImageLayout& imageLayout : images) {
        painter.drawRect(imageLayout.rect);
    }

    painter.setPen(QPen(theme::BoxImage, qMax(1.0 / m_zoom, 0.6), Qt::DashDotLine));
    painter.drawRect(bounds);

    painter.restore();
}

void CanvasWidget::paintOverflowMark(QPainter& painter, const QRectF& page, const QRectF& bounds) const
{
    if (!bounds.isValid() || !page.isValid()) {
        return;
    }

    constexpr qreal kEpsilon = 0.5;

    const bool overflows = bounds.bottom() > page.bottom() + kEpsilon
        || bounds.right() > page.right() + kEpsilon
        || bounds.left() < page.left() - kEpsilon
        || bounds.top() < page.top() - kEpsilon;
    if (!overflows) {
        return;
    }

    painter.save();
    painter.setPen(QPen(theme::Warning, qMax(1.2 / m_zoom, 0.7), Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(page);
    painter.restore();
}

void CanvasWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        if (m_input.press && m_input.press(widgetToPaper(event->position()), event->modifiers())) {
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void CanvasWidget::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF paperPoint = widgetToPaper(event->position());
    emit pointerMoved(paperPoint);
    if (m_input.move && m_input.move(paperPoint, event->buttons(), event->modifiers())) {
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_input.release &&
        m_input.release(widgetToPaper(event->position()), event->modifiers())) {
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void CanvasWidget::contextMenuEvent(QContextMenuEvent* event)
{
    const auto paper = event->reason() == QContextMenuEvent::Keyboard && caretOnPaper().isValid()
        ? caretOnPaper().center() : widgetToPaper(event->pos());
    const auto global = event->reason() == QContextMenuEvent::Keyboard
        ? mapToGlobal(paperToWidget(paper).toPoint()) : event->globalPos();
    if (m_input.contextMenu && m_input.contextMenu(paper, global)) {
        event->accept();
        return;
    }
    QWidget::contextMenuEvent(event);
}

void CanvasWidget::wheelEvent(QWheelEvent* event)
{
    if (event->modifiers().testFlag(Qt::ControlModifier)) {
        int delta = event->angleDelta().y();
        if (delta == 0) {
            delta = event->pixelDelta().y();
        }
        if (delta != 0) {
            emit zoomWheelRequested(delta, event->globalPosition());
            event->accept();
            return;
        }
    }
    QWidget::wheelEvent(event);
}

void CanvasWidget::keyPressEvent(QKeyEvent* event)
{
    // 直接送到画布的按键和菜单使用同一个动作。
    const QKeySequence shortcut(event->keyCombination());
    for (auto* action : actions()) {
        if (action->isEnabled() && action->shortcuts().contains(shortcut)) {
            action->trigger();
            event->accept();
            return;
        }
    }
    if (m_input.key && m_input.key({event->key(), event->modifiers(), event->text()})) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void CanvasWidget::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    setCaretBlinking(caretOnPaper().isValid() && m_editorState.preedit.text.isEmpty());
    refreshInputMethod();
    update();
}

void CanvasWidget::focusOutEvent(QFocusEvent* event)
{
    QWidget::focusOutEvent(event);
    setCaretBlinking(false);
    if (m_input.focusLost)
        m_input.focusLost();
    update();
}

void CanvasWidget::inputMethodEvent(QInputMethodEvent* event)
{
    editor::interaction::ImeInput input;
    input.preedit = event->preeditString();
    input.commit = event->commitString();
    input.replacementStart = event->replacementStart();
    input.replacementLength = event->replacementLength();
    for (const auto& attribute : event->attributes()) {
        if (attribute.type == QInputMethodEvent::Cursor) {
            input.preeditCursor = attribute.start;
            break;
        }
    }
    if (m_input.ime && m_input.ime(input)) {
        event->accept();
        return;
    }
    QWidget::inputMethodEvent(event);
}

QVariant CanvasWidget::inputMethodQuery(Qt::InputMethodQuery query) const
{
    namespace interaction = editor::interaction;
    const auto& caret = m_editorState.caret;
    const auto* text = m_containerSelection.empty()
        ? interaction::findTextContent(m_snapshot, caret.containerId) : nullptr;
    const int anchor = m_editorState.selectionAnchor.value_or(caret.offset);
    switch (query) {
    case Qt::ImEnabled:
        return text != nullptr;
    case Qt::ImCursorRectangle:
        return caretRectInWidget();
    case Qt::ImAnchorRectangle: {
        const auto& selection = m_editorState.selection;
        if (!selection || selection->rects.empty())
            return caretRectInWidget();
        const auto& anchorRect = anchor == selection->range.start ? selection->rects.front() : selection->rects.back();
        return rectToWidget(interaction::caretRect(m_result, caret.containerId, anchor, anchorRect.center().y()));
    }
    case Qt::ImSurroundingText:
        return text ? text->text : QString{};
    case Qt::ImCursorPosition:
    case Qt::ImAbsolutePosition:
        return caret.offset;
    case Qt::ImAnchorPosition:
        return anchor;
    case Qt::ImCurrentSelection:
        return interaction::selectedText(m_editorState, m_snapshot);
    default:
        return QWidget::inputMethodQuery(query);
    }
}
