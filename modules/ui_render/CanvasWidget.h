 #pragma once

#include "ContainerDragEngine.h"
#include "DocumentSnapshot.h"
#include "InteractionTypes.h"
#include "LayoutResult.h"
#include "PagedLayout.h"

#include <QPointF>
#include <QTimer>
#include <QWidget>
#include <functional>

class CanvasWidget : public QWidget
{
    Q_OBJECT

public:
    struct InputHandlers {
        std::function<bool(QPointF, Qt::KeyboardModifiers)> press;
        std::function<bool(QPointF, Qt::MouseButtons, Qt::KeyboardModifiers)> move;
        std::function<bool(QPointF, Qt::KeyboardModifiers)> release;
        std::function<bool(const editor::interaction::KeyInput&)> key;
        std::function<bool(const editor::interaction::ImeInput&)> ime;
        std::function<void()> focusLost;
        std::function<bool(QPointF, QPoint)> contextMenu;
    };

    explicit CanvasWidget(QWidget* parent = nullptr);

    void setDocumentData(const editor::data::DocumentSnapshot& snapshot,
                         const editor::data::LayoutResult& result,
                         const editor::layout::v02::PagedLayoutResult* pages = nullptr);
    int pageCount() const;
    int pageNumberNear(qreal paperY) const;

    void setInputHandlers(InputHandlers handlers);
    void setEditorState(const editor::interaction::InteractionState& state,
                        const editor::data::TextStyle& style);
    void setContainerFeedback(const editor::interaction::ContainerSelectionState& selection,
                              const editor::data::ContainerId& hovered,
                              const std::optional<editor::interaction::DragDropPlan>& plan);
    void refreshInputMethod();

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
    void zoomChanged(qreal zoom);
    void zoomWheelRequested(int angleDeltaY, const QPointF& globalPos);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private:
    void rebuildGeometry();
    QRectF contentAreaInPaper() const;
    void paintPaper(QPainter& painter, const QRectF& paper) const;
    void paintPaged(QPainter& painter, const QPaintEvent& event) const;
    void paintContent(QPainter& painter, const std::vector<editor::data::TextFragment>& fragments,
                      const std::vector<editor::data::ImageLayout>& images) const;
    void paintSelectionAndCaret(QPainter& painter) const;
    void paintContainerFeedback(QPainter& painter) const;
    void paintLayoutBoxes(QPainter& painter, const std::vector<editor::data::ContainerLayout>& containers,
                          const std::vector<editor::data::TextFragment>& fragments,
                          const std::vector<editor::data::ImageLayout>& images, const QRectF& bounds) const;
    void paintOverflowMark(QPainter& painter, const QRectF& page, const QRectF& bounds) const;
    QFont preeditFont() const;
    QRectF caretOnPaper() const;
    QRectF rectToWidget(const QRectF& paperRect) const;

    editor::data::DocumentSnapshot m_snapshot;
    editor::data::LayoutResult m_result;
    editor::layout::v02::PagedLayoutResult m_paged;

    InputHandlers m_input;
    editor::interaction::InteractionState m_editorState;
    editor::data::TextStyle m_editorStyle;
    editor::interaction::ContainerSelectionState m_containerSelection;
    editor::data::ContainerId m_hoveredContainer;
    std::optional<editor::interaction::DragDropPlan> m_dragPlan;

    qreal m_zoom = 1.0;
    QPointF m_origin;
    bool m_showBoxes = false;

    QTimer m_blinkTimer;
    bool m_caretVisible = true;

    static constexpr int kCanvasMargin = 36;
    static constexpr qreal kFallbackPaperWidth = 760;
    static constexpr qreal kFallbackPaperHeight = 1000;
};
