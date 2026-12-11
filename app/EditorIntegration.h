#pragma once

#include "EditorSession.h"

#include <QPointF>

#include <optional>

class CanvasWidget;
class MainWindow;
class QAction;
class QComboBox;
class QDoubleSpinBox;
class QFontComboBox;
class QLabel;
class QScrollArea;

namespace editor::app {

class EditorInput;

class EditorIntegration : public QObject {
public:
    explicit EditorIntegration(MainWindow& window);
    ~EditorIntegration() override;

    EditorSession& session() { return session_; }

private:
    void bindActions();
    void refresh(bool layoutChanged);
    void refreshToolbar();
    void setCharStyle(const data::TextStyleOverride& style);
    void setParagraphRole(int level);
    void setZoom(qreal zoom);
    void restoreZoomAnchor();
    void insertImage(data::PlacementMode placement);
    void exportWord();

    MainWindow& window_;
    EditorSession session_;
    CanvasWidget* canvas_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    EditorInput* input_ = nullptr;
    QFontComboBox* font_ = nullptr;
    QDoubleSpinBox* size_ = nullptr;
    QComboBox* paragraph_ = nullptr;
    QAction* bold_ = nullptr;
    QAction* italic_ = nullptr;
    QAction* underline_ = nullptr;
    QLabel* caret_ = nullptr;
    QLabel* zoom_ = nullptr;
    // 延迟恢复滚动锚点用：只保留最新一次的锚点，回调也只挂一次，
    // 避免连续缩放时旧的延迟回调把视角拉回中途位置。
    std::optional<QPointF> pendingZoomAnchor_;
    bool zoomRestorePending_ = false;
};

} // namespace editor::app
