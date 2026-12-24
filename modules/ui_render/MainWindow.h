#pragma once

#include "DocumentSnapshot.h"
#include "LayoutResult.h"
#include "PagedLayout.h"

#include <QMainWindow>
#include <array>
#include <functional>
#include <optional>

namespace Ui {
class MainWindow;
}

class QAction;
class CanvasWidget;
class QComboBox;
class QDoubleSpinBox;
class QFontComboBox;
class QLabel;
class QScrollArea;
class QSlider;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    struct EditorActions {
        QAction* newDocument = nullptr;
        QAction* open = nullptr;
        QAction* save = nullptr;
        QAction* saveAs = nullptr;
        QAction* exportWord = nullptr;
        QAction* selectAll = nullptr;
        QAction* cut = nullptr;
        QAction* copy = nullptr;
        QAction* paste = nullptr;
        QAction* bold = nullptr;
        QAction* italic = nullptr;
        QAction* underline = nullptr;
        QAction* color = nullptr;
        QAction* insertImage = nullptr;
        QAction* insertFloatingImage = nullptr;
        QAction* undo = nullptr;
        QAction* redo = nullptr;
        std::array<QAction*, 4> alignment{};
    };

    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    CanvasWidget* canvas() const;
    QScrollArea* scrollArea() const;
    QFontComboBox* fontSelector() const { return m_fontCombo; }
    QDoubleSpinBox* sizeSelector() const { return m_sizeSpin; }
    QComboBox* paragraphSelector() const { return m_styleCombo; }
    const EditorActions& editorActions() const { return m_actions; }

    // 画布每次收到同一版本的快照和排版结果。
    void updateLayoutData(const editor::data::DocumentSnapshot& snapshot,
                          const editor::data::LayoutResult& result,
                          const editor::layout::v02::PagedLayoutResult* pages = nullptr);
    void showCaretOffset(std::optional<int> offset);
    void setDocumentTitleText(const QString& title, bool dirty);
    void setCloseHandler(std::function<bool()> handler);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void buildActions();
    void buildTitleCorner();
    void buildToolBar();
    void buildStatusBar();
    void setZoom(qreal zoom, std::optional<QPointF> viewportAnchor = std::nullopt);
    void showZoom(qreal zoom);
    void showPageNumber();
    void updateLayoutStatus(const editor::data::LayoutResult& result);

    Ui::MainWindow* ui = nullptr;
    EditorActions m_actions;
    QFontComboBox* m_fontCombo = nullptr;
    QDoubleSpinBox* m_sizeSpin = nullptr;
    QComboBox* m_styleCombo = nullptr;

    QLabel* m_titleLabel = nullptr;
    QLabel* m_pointerLabel = nullptr;
    QLabel* m_pageLabel = nullptr;
    QLabel* m_caretLabel = nullptr;
    QLabel* m_overflowLabel = nullptr;
    QLabel* m_zoomLabel = nullptr;
    QSlider* m_zoomSlider = nullptr;
    std::function<bool()> m_closeHandler;
};
