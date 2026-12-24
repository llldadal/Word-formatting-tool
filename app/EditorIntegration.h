#pragma once

#include "EditorSession.h"

class CanvasWidget;
class MainWindow;
class QMenu;
class QScrollArea;

namespace editor::app {

class EditorIntegration : public QObject {
public:
    explicit EditorIntegration(MainWindow& window);
    ~EditorIntegration() override;

    EditorSession& session() { return session_; }

private:
    void bindActions();
    void bindCanvas();
    void refresh(bool layoutChanged);
    void refreshToolbar();
    void refreshContainerFeedback();
    void refreshDocumentTitle();
    bool confirmDiscardChanges();
    void setCharStyle(const data::TextStyleOverride& style);
    void setParagraphRole(int level);
    void runAction(interaction::EditActionKind kind);
    void copyOrCut(bool cut);
    void insertImage(data::PlacementMode placement);
    void openFile();
    bool saveFile(bool forceSaveAs);
    void exportWord();

    bool pointerPress(QPointF paperPoint, Qt::KeyboardModifiers modifiers);
    bool pointerMove(QPointF paperPoint, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers);
    bool pointerRelease(QPointF paperPoint, Qt::KeyboardModifiers modifiers);
    bool key(const interaction::KeyInput& input);
    bool showContextMenu(QPointF paperPoint, QPoint globalPosition);
    void cancelGesture();

    struct ContainerDrag {
        interaction::ContainerHitResult hit;
        QPointF start;
        QRectF rect;
        QRectF parentContent;
        data::ContainerType type;
        data::ContainerGeometry geometry;
        QSizeF imageSize;
        data::PlacementMode placement;
        std::size_t page;
        quint64 revision;
        bool moved = false;
    };

    MainWindow& window_;
    EditorSession session_;
    CanvasWidget* canvas_;
    QScrollArea* scroll_;
    std::optional<ContainerDrag> drag_;
    std::optional<interaction::DragDropPlan> dragPlan_;
    data::ContainerId hovered_;
    QString lastDirectory_;
    std::unique_ptr<QMenu> contextMenu_;
};

} // namespace editor::app
