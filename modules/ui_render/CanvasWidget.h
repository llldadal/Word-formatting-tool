 #pragma once

#include "DocumentSnapshot.h"
#include "LayoutResult.h"
#include "PagedLayout.h"

#include <QPointF>
#include <QTimer>
#include <QWidget>

namespace editor::interaction {
class EditorInteraction;
}

class CanvasWidget : public QWidget
{
    Q_OBJECT

public:
    explicit CanvasWidget(QWidget* parent = nullptr);

    void setDocumentData(const editor::data::DocumentSnapshot& snapshot,
                         const editor::data::LayoutResult& result);

    // v0.2 多页排版：非空时画布按页纵向堆叠绘制；传入空结果即回到上面的单页路径。
    void setDocumentData(const editor::data::DocumentSnapshot& snapshot,
                         const editor::layout::v02::PagedLayoutResult& result);

    void setInteraction(editor::interaction::EditorInteraction* interaction);

    void setZoom(qreal zoom);
    qreal zoom() const { return m_zoom; }

    void setShowLayoutBoxes(bool show);
    bool showLayoutBoxes() const { return m_showBoxes; }

    qreal zoomToFitWidth(qreal viewportWidthInWidget) const;

    QPointF paperToWidget(const QPointF& paperPoint) const;
    QPointF widgetToPaper(const QPointF& widgetPoint) const;
    QRectF caretRectInWidget() const;
    bool isCaretVisible() const { return m_caretVisible; }
    void resetCaretBlink();
    void setCaretBlinking(bool active);

signals:
    void pointerMoved(const QPointF& paperPoint);
    void caretBlinkChanged(bool visible);
    void zoomWheelRequested(int angleDeltaY, const QPointF& globalPos);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private:
    void rebuildGeometry();
    QRectF contentAreaInPaper() const;
    void paintContent(QPainter& painter) const;
    void paintSelectionAndCaret(QPainter& painter) const;
    void paintLayoutBoxes(QPainter& painter) const;
    void paintOverflowMark(QPainter& painter) const;
    void updateBlinkTimer();

    // v0.2 多页排版渲染。以下声明均为新增，上面的单页实现保持原样。
    QRectF firstPageRectInPaper() const;
    qreal pageStrideInPaper() const;
    QRectF pagedAreaInPaper() const;
    void paintPaged(QPainter& painter) const;
    void paintPagedPage(QPainter& painter, const editor::layout::v02::LayoutPage& page,
                        const QRectF& visibleInPage) const;
    // 多页路径下逐页绘制排版框，样式与单页 paintLayoutBoxes 保持一致。
    void paintPagedLayoutBoxes(QPainter& painter, const editor::layout::v02::LayoutPage& page) const;
    // 多页路径下逐页标记内容溢出，判定与样式与单页 paintOverflowMark 保持一致。
    void paintPagedOverflowMark(QPainter& painter, const editor::layout::v02::LayoutPage& page) const;

    editor::data::DocumentSnapshot m_snapshot;
    editor::data::LayoutResult m_result;
    editor::layout::v02::PagedLayoutResult m_paged;   // 非空表示多页路径

    editor::interaction::EditorInteraction* m_interaction = nullptr;

    qreal m_zoom = 1.0;
    QPointF m_origin;
    bool m_showBoxes = false;

    QTimer m_blinkTimer;
    bool m_caretVisible = true;

    static constexpr int kCanvasMargin = 36;
    static constexpr qreal kFallbackPaperWidth = 760;
    static constexpr qreal kFallbackPaperHeight = 1000;
    static constexpr qreal kPageGapInPaper = 24;   // v0.2 多页：页与页之间的纸张间距
};