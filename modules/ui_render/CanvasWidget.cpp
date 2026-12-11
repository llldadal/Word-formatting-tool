#include "CanvasWidget.h"

#include <QFocusEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleHints>
#include <QTextLayout>
#include <QTextLine>
#include <QWheelEvent>
#include <cmath>

using namespace editor::data;

CanvasWidget::CanvasWidget(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setMouseTracking(true);
    setCursor(Qt::IBeamCursor);

    rebuildGeometry();

    m_blinkTimer.setInterval(530);
    connect(&m_blinkTimer, &QTimer::timeout, this, [this]() {
        m_caretVisible = !m_caretVisible;
        emit caretBlinkChanged(m_caretVisible);
        if (m_interaction) {
            update();
        }
    });
}

void CanvasWidget::setDocumentData(const DocumentSnapshot& snapshot, const LayoutResult& result)
{
    m_snapshot = snapshot;
    m_result = result;
    rebuildGeometry();
    update();
}

void CanvasWidget::setDocumentData(const DocumentSnapshot& snapshot,
                                   const editor::layout::v02::PagedLayoutResult& result)
{
    m_snapshot = snapshot;
    m_paged = result;
    // 多页路径接管绘制后，单页结果只保留版本一致性，避免版本校验误伤。
    m_result = LayoutResult();
    m_result.documentRevision = snapshot.revision;
    if (!m_paged.pages.empty()) {
        m_result.pageRect = m_paged.pages.front().pageRect;
        m_result.contentRect = m_paged.pages.front().contentRect;
    }
    rebuildGeometry();
    update();
}

void CanvasWidget::setInteraction(editor::interaction::EditorInteraction* interaction)
{
    m_interaction = interaction;
    // updateBlinkTimer(); // 暂时注释，等真实交互模块接入后再打开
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

QRectF CanvasWidget::caretRectInWidget() const
{
    // 暂时返回空，等真实交互模块接入后，换成 m_interaction->caretRectangle()
    return QRectF();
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
    if (m_interaction) {
        update();
    }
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
    if (!m_paged.pages.empty()) {
        return pagedAreaInPaper();
    }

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

void CanvasWidget::paintEvent(QPaintEvent*)
{
    if (!m_paged.pages.empty()) {
        QPainter painter(this);
        paintPaged(painter);
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    painter.fillRect(rect(), QColor(0xd9, 0xdc, 0xe0));

    const QRectF page = m_result.pageRect;
    const QRectF pageWidget(paperToWidget(page.topLeft()),
                            QSizeF(page.width() * m_zoom, page.height() * m_zoom));

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 38));
    painter.drawRoundedRect(pageWidget.translated(4, 5), 2, 2);
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(pageWidget, 2, 2);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0xbf, 0xc5, 0xcb), 1));
    painter.drawRoundedRect(pageWidget, 2, 2);

    painter.save();
    painter.translate(m_origin);
    painter.scale(m_zoom, m_zoom);
    paintContent(painter);
    paintSelectionAndCaret(painter);
    if (m_showBoxes) {
        paintLayoutBoxes(painter);
    }
    paintOverflowMark(painter);
    painter.restore();
}

void CanvasWidget::paintContent(QPainter& painter) const
{
    Q_ASSERT(m_result.documentRevision == m_snapshot.revision);
    if (m_result.documentRevision != m_snapshot.revision) {
        return;
    }

    const QRectF visibleInPaper = QRectF(widgetToPaper(QPointF(0, 0)),
                                         widgetToPaper(QPointF(width(), height()))).normalized();

    painter.setPen(QColor(0x1a, 0x1a, 0x1a));
    for (const TextFragment& fragment : m_result.textFragments) {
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
        if (!fragment.rect.isValid() || !fragment.rect.intersects(visibleInPaper)) {
            continue;
        }

        painter.save();
        QRectF clip = fragment.rect;
        const int lineStart = line.textStart();
        const int lineLength = line.textLength();
        const int from = qBound(0, fragment.sourceRange.start - lineStart, lineLength);
        const int to = qBound(from, fragment.sourceRange.end - lineStart, lineLength);
        if (to > from) {
            const qreal glyphLeft = line.x() + line.cursorToX(from);
            const qreal glyphRight = line.x() + line.cursorToX(to);
            clip = clip.united(QRectF(QPointF(glyphLeft, fragment.rect.top()),
                                      QSizeF(qMax(0.0, glyphRight - glyphLeft), fragment.rect.height())));
        }
        painter.setClipRect(clip);
        line.draw(&painter, fragment.rect.topLeft() - layout->position() - line.position());
        painter.restore();
    }

    for (const ImageLayout& imageLayout : m_result.images) {
        if (!imageLayout.rect.isValid() || !imageLayout.rect.intersects(visibleInPaper)) {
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
    if (!m_interaction) {
        return;
    }

    // 光标、选区、输入法的绘制
    /*
    const QVector<QRectF> selection = m_interaction->selectionRectangles();
    if (!selection.isEmpty()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0x2f, 0x80, 0xed, 64));
        for (const QRectF& rect : selection) {
            painter.drawRect(rect);
        }
    }

    if (!m_interaction->hasFocus()) {
        return;
    }

    const QRectF caret = m_interaction->caretRectangle();
    if (!caret.isValid()) {
        return;
    }

    const QString preedit = m_interaction->preedit();
    const TextStyle style = m_interaction->currentStyle();
    QFont font(style.fontFamily);
    font.setPointSizeF(style.fontSizePt);
    font.setBold(style.bold);
    font.setItalic(style.italic);

    if (preedit.isEmpty()) {
        if (!m_caretVisible) {
            return;
        }
        painter.setPen(QPen(QColor(0x1a, 0x1a, 0x1a), qMax(1.0 / m_zoom, 0.8)));
        painter.drawLine(QPointF(caret.left(), caret.top()),
                         QPointF(caret.left(), caret.bottom()));
        return;
    }

    // 输入法预编辑内容
    const QFontMetricsF metrics(font);
    const qreal baseline = caret.top() + (caret.height() - metrics.height()) / 2.0 + metrics.ascent();
    painter.setFont(font);
    painter.setPen(QColor(0x1a, 0x1a, 0x1a));
    painter.drawText(QPointF(caret.left(), baseline), preedit);
    painter.drawLine(QPointF(caret.left(), baseline + 2.0),
                     QPointF(caret.left() + metrics.horizontalAdvance(preedit), baseline + 2.0));

    const qreal caretX = caret.left()
        + metrics.horizontalAdvance(preedit.left(m_interaction->preeditCaret()));
    painter.setPen(QPen(QColor(0x1a, 0x1a, 0x1a), qMax(1.0 / m_zoom, 0.8)));
    painter.drawLine(QPointF(caretX, caret.top()), QPointF(caretX, caret.top() + caret.height()));
    */
    if (!hasFocus()) {
        return;
    }
    painter.setPen(QPen(QColor(0x1a, 0x1a, 0x1a), 1.0));
    painter.drawLine(QPointF(100, 100), QPointF(100, 120));
    Q_UNUSED(painter);
}

void CanvasWidget::paintLayoutBoxes(QPainter& painter) const
{
    painter.save();
    painter.setBrush(Qt::NoBrush);

    painter.setPen(QPen(QColor(0x2f, 0x80, 0xed, 190), qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ContainerLayout& layout : m_result.containers) {
        painter.drawRect(layout.rect);
    }

    painter.setPen(QPen(QColor(0xf2, 0x99, 0x4a, 200), qMax(0.8 / m_zoom, 0.4), Qt::DotLine));
    for (const TextFragment& fragment : m_result.textFragments) {
        painter.drawRect(fragment.rect);
    }

    painter.setPen(QPen(QColor(0x27, 0xae, 0x60, 200), qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ImageLayout& imageLayout : m_result.images) {
        painter.drawRect(imageLayout.rect);
    }

    painter.setPen(QPen(QColor(0x9b, 0x51, 0xe0, 220), qMax(1.0 / m_zoom, 0.6), Qt::DashDotLine));
    painter.drawRect(m_result.layoutBounds);

    painter.restore();
}

void CanvasWidget::paintOverflowMark(QPainter& painter) const
{
    if (!m_result.layoutBounds.isValid() || !m_result.pageRect.isValid()) {
        return;
    }

    constexpr qreal kEpsilon = 0.5;
    const QRectF& page = m_result.pageRect;
    const QRectF& bounds = m_result.layoutBounds;

    const bool overflows = bounds.bottom() > page.bottom() + kEpsilon
        || bounds.right() > page.right() + kEpsilon
        || bounds.left() < page.left() - kEpsilon
        || bounds.top() < page.top() - kEpsilon;
    if (!overflows) {
        return;
    }

    painter.save();
    painter.setPen(QPen(QColor(0xe0, 0x4b, 0x3d, 220), qMax(1.2 / m_zoom, 0.7), Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(page);
    painter.restore();
}

void CanvasWidget::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    if (m_interaction && event->button() == Qt::LeftButton) {
        // m_interaction->mousePress(widgetToPaper(event->position()), event->modifiers());
        update();
    }
    QWidget::mousePressEvent(event);
}

void CanvasWidget::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF paperPoint = widgetToPaper(event->position());
    emit pointerMoved(paperPoint);

    if (m_interaction && (event->buttons() & Qt::LeftButton)) {
        // m_interaction->mouseMove(paperPoint);
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_interaction) {
        // m_interaction->mouseRelease();
        update();
    }
    QWidget::mouseReleaseEvent(event);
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
    if(event->text().length()>0){
        qDebug()<<"按下键盘"<<event->text();
    }

    QWidget::keyPressEvent(event);
}

void CanvasWidget::focusInEvent(QFocusEvent* event)
{
    if (m_interaction) {
        // m_interaction->setFocus(true);
    }
    m_caretVisible = true;
    // updateBlinkTimer();
    update();
    QWidget::focusInEvent(event);
}

void CanvasWidget::focusOutEvent(QFocusEvent* event)
{
    if (m_interaction) {
        // m_interaction->setFocus(false);
        // m_interaction->clearPreedit();
    }
    m_blinkTimer.stop();
    update();
    QWidget::focusOutEvent(event);
}

void CanvasWidget::inputMethodEvent(QInputMethodEvent* event)
{
    if (!m_interaction) {
        QWidget::inputMethodEvent(event);
        return;
    }
    // 暂时交给父类，等接入后取消注释
    QWidget::inputMethodEvent(event);
}

QVariant CanvasWidget::inputMethodQuery(Qt::InputMethodQuery query) const
{
    // 暂时返回父类默认值
    return QWidget::inputMethodQuery(query);
}

void CanvasWidget::updateBlinkTimer()
{
    if (m_interaction /* && m_interaction->hasFocus() */) {
        m_caretVisible = true;
        m_blinkTimer.start();
    } else {
        m_blinkTimer.stop();
    }
}

QRectF CanvasWidget::firstPageRectInPaper() const
{
    if (!m_paged.pages.empty() && m_paged.pages.front().pageRect.isValid()) {
        return m_paged.pages.front().pageRect;
    }
    return QRectF(0, 0, kFallbackPaperWidth, kFallbackPaperHeight);
}

qreal CanvasWidget::pageStrideInPaper() const
{
    // 所有页共用同一纸张尺寸：以首页高度为一页步长，加页间距纵向堆叠。
    const qreal height = firstPageRectInPaper().height();
    return height + kPageGapInPaper;
}

QRectF CanvasWidget::pagedAreaInPaper() const
{
    const QRectF first = firstPageRectInPaper();
    const int count = static_cast<int>(m_paged.pages.size());

    qreal left = first.left();
    qreal right = first.right();
    for (const editor::layout::v02::LayoutPage& page : m_paged.pages) {
        if (page.layoutBounds.isValid()) {
            left = qMin(left, page.layoutBounds.left());
            right = qMax(right, page.layoutBounds.right());
        }
    }

    const qreal top = first.top();
    const qreal bottom = first.top() + pageStrideInPaper() * (count - 1) + first.height();

    QRectF area(left, top, right - left, bottom - top);
    if (!area.isValid()) {
        area = first;
    }
    return area;
}

void CanvasWidget::paintPaged(QPainter& painter) const
{
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    painter.fillRect(rect(), QColor(0xd9, 0xdc, 0xe0));

    const QRectF first = firstPageRectInPaper();
    const QRectF visibleInPaper = QRectF(widgetToPaper(QPointF(0, 0)),
                                         widgetToPaper(QPointF(width(), height()))).normalized();

    for (size_t index = 0; index < m_paged.pages.size(); ++index) {
        const qreal offsetY = first.top() + pageStrideInPaper() * static_cast<qreal>(index);

        const QRectF pageWidget(paperToWidget(QPointF(first.left(), offsetY)),
                                QSizeF(first.width() * m_zoom, first.height() * m_zoom));
        // 整页完全在视口外时跳过绘制，但滚动条范围已按总高度算好，滚动能到位。
        if (!pageWidget.intersects(rect())) {
            continue;
        }

        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 38));
        painter.drawRoundedRect(pageWidget.translated(4, 5), 2, 2);
        painter.setBrush(Qt::white);
        painter.drawRoundedRect(pageWidget, 2, 2);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(0xbf, 0xc5, 0xcb), 1));
        painter.drawRoundedRect(pageWidget, 2, 2);

        painter.save();
        painter.translate(m_origin.x(), m_origin.y() + offsetY * m_zoom);
        painter.scale(m_zoom, m_zoom);
        paintPagedPage(painter, m_paged.pages[index], visibleInPaper.translated(0, -offsetY));
        if (m_showBoxes) {
            paintPagedLayoutBoxes(painter, m_paged.pages[index]);
        }
        // 与单页路径一致：溢出标记始终参与，不受"显示排版框"开关影响。
        paintPagedOverflowMark(painter, m_paged.pages[index]);
        painter.restore();
    }
}

// 多页路径的排版框：矩形都是该页纸张内的局部坐标，调用方已把坐标系平移缩放到这一页。
void CanvasWidget::paintPagedLayoutBoxes(QPainter& painter,
                                         const editor::layout::v02::LayoutPage& page) const
{
    painter.save();
    painter.setBrush(Qt::NoBrush);

    painter.setPen(QPen(QColor(0x2f, 0x80, 0xed, 190), qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ContainerLayout& layout : page.containers) {
        painter.drawRect(layout.rect);
    }

    painter.setPen(QPen(QColor(0xf2, 0x99, 0x4a, 200), qMax(0.8 / m_zoom, 0.4), Qt::DotLine));
    for (const TextFragment& fragment : page.textFragments) {
        painter.drawRect(fragment.rect);
    }

    painter.setPen(QPen(QColor(0x27, 0xae, 0x60, 200), qMax(0.9 / m_zoom, 0.5), Qt::DashLine));
    for (const ImageLayout& imageLayout : page.images) {
        painter.drawRect(imageLayout.rect);
    }

    painter.setPen(QPen(QColor(0x9b, 0x51, 0xe0, 220), qMax(1.0 / m_zoom, 0.6), Qt::DashDotLine));
    painter.drawRect(page.layoutBounds);

    painter.restore();
}

// 多页路径的溢出标记：某页内容的包围盒顶破该页纸张就描红框。
// 排版模块把超宽、超高的行留在原页（而不是裁掉），这类页正是要靠这个红框暴露出来。
void CanvasWidget::paintPagedOverflowMark(QPainter& painter,
                                          const editor::layout::v02::LayoutPage& page) const
{
    if (!page.layoutBounds.isValid() || !page.pageRect.isValid()) {
        return;
    }

    constexpr qreal kEpsilon = 0.5;
    const QRectF& paper = page.pageRect;
    const QRectF& bounds = page.layoutBounds;

    const bool overflows = bounds.bottom() > paper.bottom() + kEpsilon
        || bounds.right() > paper.right() + kEpsilon
        || bounds.left() < paper.left() - kEpsilon
        || bounds.top() < paper.top() - kEpsilon;
    if (!overflows) {
        return;
    }

    painter.save();
    painter.setPen(QPen(QColor(0xe0, 0x4b, 0x3d, 220), qMax(1.2 / m_zoom, 0.7), Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(paper);
    painter.restore();
}

void CanvasWidget::paintPagedPage(QPainter& painter, const editor::layout::v02::LayoutPage& page,
                                  const QRectF& visibleInPage) const
{
    painter.setPen(QColor(0x1a, 0x1a, 0x1a));
    for (const TextFragment& fragment : page.textFragments) {
        if (fragment.layoutIndex < 0
            || static_cast<size_t>(fragment.layoutIndex) >= m_paged.textLayouts.size()) {
            continue;
        }
        const QTextLayout* layout = m_paged.textLayouts[static_cast<size_t>(fragment.layoutIndex)].get();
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
        if (!fragment.rect.isValid() || !fragment.rect.intersects(visibleInPage)) {
            continue;
        }

        painter.save();
        QRectF clip = fragment.rect;
        const int lineStart = line.textStart();
        const int lineLength = line.textLength();
        const int from = qBound(0, fragment.sourceRange.start - lineStart, lineLength);
        const int to = qBound(from, fragment.sourceRange.end - lineStart, lineLength);
        if (to > from) {
            const qreal glyphLeft = line.x() + line.cursorToX(from);
            const qreal glyphRight = line.x() + line.cursorToX(to);
            clip = clip.united(QRectF(QPointF(glyphLeft, fragment.rect.top()),
                                      QSizeF(qMax(0.0, glyphRight - glyphLeft), fragment.rect.height())));
        }
        painter.setClipRect(clip);
        line.draw(&painter, fragment.rect.topLeft() - layout->position() - line.position());
        painter.restore();
    }

    for (const ImageLayout& imageLayout : page.images) {
        if (!imageLayout.rect.isValid() || !imageLayout.rect.intersects(visibleInPage)) {
            continue;
        }
        const auto resource = m_snapshot.resources.constFind(imageLayout.resourceId);
        if (resource == m_snapshot.resources.constEnd() || resource->isNull()) {
            continue;
        }
        const QRectF source = imageLayout.sourceRect.intersected(
            QRectF(0.0, 0.0, resource->width(), resource->height()));
        if (source.isEmpty()) {
            continue;
        }
        painter.drawImage(imageLayout.rect, *resource, source);
    }
}