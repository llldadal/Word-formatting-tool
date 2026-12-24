#include "MainWindow.h"
#include "ui_MainWindow.h"

#include <QAction>
#include <QActionGroup>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFontComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QTabBar>
#include <QToolButton>
#include <QWheelEvent>
#include <cmath>

static void initUiResources()
{
    Q_INIT_RESOURCE(ui);
}

namespace {

void setIcon(QAction* action, const char* name)
{
    action->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(QString::fromLatin1(name))));
}

QToolButton* buttonFor(QAction* action, QWidget* parent,
                       Qt::ToolButtonStyle style = Qt::ToolButtonIconOnly)
{
    auto* button = new QToolButton(parent);
    button->setDefaultAction(action);
    button->setToolButtonStyle(style);
    button->setIconSize(QSize(16, 16));
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::TabFocus);
    return button;
}

QFrame* separator(QWidget* parent)
{
    auto* line = new QFrame(parent);
    line->setObjectName(QStringLiteral("ribbonSeparator"));
    line->setFixedSize(1, 22);
    return line;
}

} // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    initUiResources();
    ui->setupUi(this);
    QFile theme(QStringLiteral(":/theme.qss"));
    if (theme.open(QIODevice::ReadOnly))
        setStyleSheet(QString::fromUtf8(theme.readAll()));

    buildActions();
    buildTitleCorner();
    buildToolBar();
    buildStatusBar();

    connect(ui->actionQuit, &QAction::triggered, this, &QWidget::close);
    connect(ui->actionZoomIn, &QAction::triggered, this, [this] { setZoom(canvas()->zoom() * 1.1); });
    connect(ui->actionZoomOut, &QAction::triggered, this, [this] { setZoom(canvas()->zoom() / 1.1); });
    connect(ui->actionZoomActual, &QAction::triggered, this, [this] { setZoom(1); });
    connect(ui->actionFitWidth, &QAction::triggered, this, [this] {
        setZoom(canvas()->zoomToFitWidth(scrollArea()->viewport()->width()));
    });
    connect(ui->actionShowBoxes, &QAction::toggled, canvas(), &CanvasWidget::setShowLayoutBoxes);
    connect(canvas(), &CanvasWidget::zoomChanged, this, &MainWindow::showZoom);
    connect(scrollArea()->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        showPageNumber();
        canvas()->update();
    });
    connect(scrollArea()->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        canvas()->update();
    });
    connect(canvas(), &CanvasWidget::zoomWheelRequested, this, [this](int delta, const QPointF& globalPos) {
        const auto anchor = scrollArea()->viewport()->mapFromGlobal(globalPos);
        setZoom(canvas()->zoom() * std::pow(1.1, static_cast<qreal>(delta) / 120.0), anchor);
    });
    connect(canvas(), &CanvasWidget::pointerMoved, this, [this](const QPointF& paper) {
        m_pointerLabel->setText(QStringLiteral("纸张 (%1, %2)").arg(qRound(paper.x())).arg(qRound(paper.y())));
    });
    scrollArea()->viewport()->installEventFilter(this);

    editor::data::DocumentSnapshot snapshot;
    snapshot.page.size = QSizeF(760, 1000);
    editor::data::LayoutResult layout;
    layout.pageRect = QRectF(QPointF{}, snapshot.page.size);
    layout.layoutBounds = layout.pageRect;
    layout.documentRevision = snapshot.revision;
    updateLayoutData(snapshot, layout);
}

MainWindow::~MainWindow()
{
    delete ui;
}

CanvasWidget* MainWindow::canvas() const
{
    return ui->canvas;
}

QScrollArea* MainWindow::scrollArea() const
{
    return ui->scrollArea;
}

void MainWindow::buildActions()
{
    m_actions.newDocument = ui->actionNew;
    m_actions.open = ui->actionOpen;
    m_actions.save = ui->actionSave;
    m_actions.saveAs = ui->actionSaveAs;
    m_actions.exportWord = ui->actionExportWord;
    m_actions.selectAll = ui->actionSelectAll;
    m_actions.bold = ui->actionBold;
    m_actions.italic = ui->actionItalic;
    m_actions.underline = ui->actionUnderline;
    m_actions.alignment = {ui->actionAlignLeft, ui->actionAlignCenter,
                           ui->actionAlignRight, ui->actionAlignJustify};

    const auto editAction = [this](const char* name, const QString& text,
                                   QKeySequence::StandardKey shortcut, const char* icon) {
        auto* action = new QAction(text, this);
        action->setObjectName(QString::fromLatin1(name));
        action->setShortcuts(shortcut);
        action->setShortcutContext(Qt::WidgetShortcut);
        canvas()->addAction(action);
        ui->menuEdit->insertAction(ui->actionSelectAll, action);
        setIcon(action, icon);
        return action;
    };
    m_actions.undo = editAction("actionUndo", tr("撤销"), QKeySequence::Undo, "undo");
    m_actions.redo = editAction("actionRedo", tr("重做"), QKeySequence::Redo, "redo");
    m_actions.undo->setEnabled(false);
    m_actions.redo->setEnabled(false);
    ui->menuEdit->insertSeparator(ui->actionSelectAll);
    m_actions.cut = editAction("actionCut", tr("剪切"), QKeySequence::Cut, "scissors");
    m_actions.copy = editAction("actionCopy", tr("复制"), QKeySequence::Copy, "copy");
    m_actions.paste = editAction("actionPaste", tr("粘贴"), QKeySequence::Paste, "clipboard");
    ui->menuEdit->insertSeparator(ui->actionSelectAll);

    auto* insertMenu = new QMenu(tr("插入(&I)"), this);
    insertMenu->setObjectName(QStringLiteral("menuInsert"));
    menuBar()->insertMenu(ui->menuFormat->menuAction(), insertMenu);
    m_actions.insertImage = insertMenu->addAction(tr("图片 · 顺序排列"));
    m_actions.insertImage->setObjectName(QStringLiteral("actionInsertImage"));
    m_actions.insertFloatingImage = insertMenu->addAction(tr("图片 · 文字绕排"));
    m_actions.insertFloatingImage->setObjectName(QStringLiteral("actionInsertFloatingImage"));
    m_actions.color = ui->menuFormat->addAction(tr("文字颜色…"));
    m_actions.color->setObjectName(QStringLiteral("actionTextColor"));

    setIcon(ui->actionNew, "file-plus");
    setIcon(ui->actionExportWord, "download");
    ui->actionExportWord->setIconText(tr("导出 Word"));
    setIcon(ui->actionBold, "bold");
    setIcon(ui->actionItalic, "italic");
    setIcon(ui->actionUnderline, "underline");
    setIcon(m_actions.color, "type-color");
    setIcon(m_actions.insertImage, "image");
    setIcon(m_actions.insertFloatingImage, "image-wrap");
    setIcon(ui->actionFitWidth, "fit-width");
    setIcon(ui->actionZoomActual, "actual-size");
    setIcon(ui->actionShowBoxes, "layout-boxes");
    setIcon(ui->actionZoomIn, "zoom-in");
    setIcon(ui->actionZoomOut, "zoom-out");

    const std::array icons{"align-left", "align-center", "align-right", "align-justify"};
    auto* alignGroup = new QActionGroup(this);
    alignGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    for (std::size_t i = 0; i < m_actions.alignment.size(); ++i) {
        auto* action = m_actions.alignment[i];
        alignGroup->addAction(action);
        setIcon(action, icons[i]);
        canvas()->addAction(action);
        action->setShortcutContext(Qt::WidgetShortcut);
    }
    for (auto* action : {ui->actionSelectAll, ui->actionBold, ui->actionItalic, ui->actionUnderline}) {
        canvas()->addAction(action);
        action->setShortcutContext(Qt::WidgetShortcut);
    }
}

void MainWindow::buildTitleCorner()
{
    auto* corner = new QWidget(menuBar());
    corner->setObjectName(QStringLiteral("titleCorner"));
    auto* layout = new QHBoxLayout(corner);
    layout->setContentsMargins(6, 2, 8, 2);
    m_titleLabel = new QLabel(tr("未命名文档"), corner);
    m_titleLabel->setObjectName(QStringLiteral("docTitle"));
    layout->addWidget(m_titleLabel);
    layout->addWidget(separator(corner));
    layout->addWidget(buttonFor(m_actions.undo, corner));
    layout->addWidget(buttonFor(m_actions.redo, corner));
    auto* exportButton = buttonFor(m_actions.exportWord, corner, Qt::ToolButtonTextBesideIcon);
    exportButton->setObjectName(QStringLiteral("exportButton"));
    exportButton->setIcon(QIcon(QStringLiteral(":/icons/download-white.svg")));
    layout->addWidget(exportButton);
    menuBar()->setCornerWidget(corner, Qt::TopRightCorner);
}

void MainWindow::buildToolBar()
{
    auto* toolbar = ui->mainToolBar;
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->toggleViewAction()->setVisible(false);

    auto* ribbon = new QWidget(toolbar);
    ribbon->setObjectName(QStringLiteral("ribbon"));
    auto* layout = new QVBoxLayout(ribbon);
    layout->setContentsMargins(10, 0, 10, 0);
    layout->setSpacing(0);
    auto* tabs = new QTabBar(ribbon);
    tabs->setObjectName(QStringLiteral("ribbonTabs"));
    tabs->setExpanding(false);
    tabs->setDrawBase(false);
    for (const auto& name : {tr("开始"), tr("插入"), tr("视图")})
        tabs->addTab(name);
    auto* pages = new QStackedWidget(ribbon);
    pages->setObjectName(QStringLiteral("ribbonPages"));
    layout->addWidget(tabs);
    layout->addWidget(pages);
    connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
    toolbar->addWidget(ribbon);

    auto* home = new QWidget(pages);
    auto* homeLayout = new QHBoxLayout(home);
    homeLayout->setContentsMargins(0, 6, 0, 6);
    homeLayout->setSpacing(6);
    for (auto* action : {m_actions.paste, m_actions.cut, m_actions.copy})
        homeLayout->addWidget(buttonFor(action, home));
    homeLayout->addWidget(separator(home));

    m_styleCombo = new QComboBox(home);
    m_styleCombo->setObjectName(QStringLiteral("paragraphSelector"));
    m_styleCombo->setFixedWidth(104);
    m_styleCombo->addItem(tr("正文"), 0);
    m_styleCombo->addItem(tr("标题"), -1);
    for (int level = 1; level <= 9; ++level)
        m_styleCombo->addItem(tr("标题 %1").arg(level), level);
    homeLayout->addWidget(m_styleCombo);

    m_fontCombo = new QFontComboBox(home);
    m_fontCombo->setObjectName(QStringLiteral("fontSelector"));
    m_fontCombo->setMinimumWidth(120);
    m_fontCombo->setMaximumWidth(184);
    m_fontCombo->setInsertPolicy(QComboBox::NoInsert);
    homeLayout->addWidget(m_fontCombo);

    m_sizeSpin = new QDoubleSpinBox(home);
    m_sizeSpin->setObjectName(QStringLiteral("fontSizeSelector"));
    m_sizeSpin->setFixedWidth(80);
    m_sizeSpin->setRange(5, 96);
    m_sizeSpin->setSpecialValueText(QStringLiteral(" "));
    m_sizeSpin->setValue(12);
    m_sizeSpin->setSuffix(QStringLiteral(" pt"));
    m_sizeSpin->setKeyboardTracking(false);
    homeLayout->addWidget(m_sizeSpin);
    homeLayout->addWidget(separator(home));

    for (auto* action : {m_actions.bold, m_actions.italic, m_actions.underline, m_actions.color})
        homeLayout->addWidget(buttonFor(action, home));
    homeLayout->addWidget(separator(home));

    auto* segmented = new QFrame(home);
    segmented->setObjectName(QStringLiteral("segmented"));
    auto* alignLayout = new QHBoxLayout(segmented);
    alignLayout->setContentsMargins(2, 2, 2, 2);
    alignLayout->setSpacing(1);
    for (auto* action : m_actions.alignment)
        alignLayout->addWidget(buttonFor(action, segmented));
    homeLayout->addWidget(segmented);
    homeLayout->addStretch();
    pages->addWidget(home);

    auto* insert = new QWidget(pages);
    auto* insertLayout = new QHBoxLayout(insert);
    insertLayout->setContentsMargins(0, 6, 0, 6);
    for (auto* action : {m_actions.insertImage, m_actions.insertFloatingImage})
        insertLayout->addWidget(buttonFor(action, insert, Qt::ToolButtonTextBesideIcon));
    insertLayout->addStretch();
    pages->addWidget(insert);

    auto* view = new QWidget(pages);
    auto* viewLayout = new QHBoxLayout(view);
    viewLayout->setContentsMargins(0, 6, 0, 6);
    viewLayout->addWidget(buttonFor(ui->actionFitWidth, view, Qt::ToolButtonTextBesideIcon));
    viewLayout->addWidget(buttonFor(ui->actionZoomActual, view, Qt::ToolButtonTextBesideIcon));
    viewLayout->addWidget(separator(view));
    viewLayout->addWidget(buttonFor(ui->actionShowBoxes, view, Qt::ToolButtonTextBesideIcon));
    viewLayout->addStretch();
    pages->addWidget(view);
}

void MainWindow::buildStatusBar()
{
    statusBar()->setSizeGripEnabled(false);
    m_caretLabel = new QLabel(statusBar());
    m_caretLabel->setObjectName(QStringLiteral("caretStatus"));
    m_pointerLabel = new QLabel(tr("纸张"), statusBar());
    statusBar()->addWidget(m_caretLabel);
    statusBar()->addWidget(m_pointerLabel);
    showCaretOffset(std::nullopt);

    m_overflowLabel = new QLabel(statusBar());
    m_overflowLabel->setObjectName(QStringLiteral("overflowPill"));
    statusBar()->addPermanentWidget(m_overflowLabel);
    m_pageLabel = new QLabel(statusBar());
    m_pageLabel->setObjectName(QStringLiteral("pageStatus"));
    statusBar()->addPermanentWidget(m_pageLabel);

    auto* zoomGroup = new QWidget(statusBar());
    auto* zoomLayout = new QHBoxLayout(zoomGroup);
    zoomLayout->setContentsMargins(2, 0, 8, 0);
    zoomLayout->setSpacing(5);
    m_zoomSlider = new QSlider(Qt::Horizontal, zoomGroup);
    m_zoomSlider->setObjectName(QStringLiteral("zoomSlider"));
    m_zoomSlider->setAccessibleName(tr("缩放比例"));
    m_zoomSlider->setRange(25, 400);
    m_zoomSlider->setFixedWidth(112);
    m_zoomLabel = new QLabel(zoomGroup);
    m_zoomLabel->setMinimumWidth(72);
    zoomLayout->addWidget(buttonFor(ui->actionZoomOut, zoomGroup));
    zoomLayout->addWidget(m_zoomSlider);
    zoomLayout->addWidget(buttonFor(ui->actionZoomIn, zoomGroup));
    zoomLayout->addWidget(m_zoomLabel);
    statusBar()->addPermanentWidget(zoomGroup);
    showZoom(canvas()->zoom());
    connect(m_zoomSlider, &QSlider::valueChanged, this, [this](int value) { setZoom(value / 100.0); });
}

void MainWindow::updateLayoutData(const editor::data::DocumentSnapshot& snapshot,
                                  const editor::data::LayoutResult& result,
                                  const editor::layout::v02::PagedLayoutResult* pages)
{
    canvas()->setDocumentData(snapshot, result, pages);
    if (pages) {
        m_overflowLabel->setToolTip({});
        if (pages->issues.empty()) {
            m_overflowLabel->setText(tr("无溢出"));
            m_overflowLabel->setProperty("state", QStringLiteral("ok"));
        } else {
            m_overflowLabel->setText(tr("排版提示 · %1 项").arg(pages->issues.size()));
            m_overflowLabel->setToolTip(pages->issues.front().reason);
            m_overflowLabel->setProperty("state", QStringLiteral("warn"));
        }
        m_overflowLabel->style()->unpolish(m_overflowLabel);
        m_overflowLabel->style()->polish(m_overflowLabel);
    } else {
        updateLayoutStatus(result);
    }
    showPageNumber();
}

void MainWindow::showCaretOffset(std::optional<int> offset)
{
    m_caretLabel->setVisible(offset.has_value());
    if (offset)
        m_caretLabel->setText(tr("光标：%1").arg(*offset));
}

void MainWindow::setDocumentTitleText(const QString& title, bool dirty)
{
    const QString name = title.isEmpty() ? tr("未命名文档") : title;
    const QString display = dirty ? QStringLiteral("%1 *").arg(name) : name;
    if (m_titleLabel)
        m_titleLabel->setText(display);
    setWindowTitle(QStringLiteral("%1 - %2").arg(display, tr("文档编辑器")));
}

void MainWindow::setCloseHandler(std::function<bool()> handler)
{
    m_closeHandler = std::move(handler);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (m_closeHandler && !m_closeHandler()) {
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == scrollArea()->viewport() && event->type() == QEvent::Resize)
        showPageNumber();
    if (watched == scrollArea()->viewport() && event->type() == QEvent::Wheel) {
        auto* wheel = static_cast<QWheelEvent*>(event);
        if (wheel->modifiers().testFlag(Qt::ControlModifier)) {
            const int delta = wheel->angleDelta().y() != 0 ? wheel->angleDelta().y() : wheel->pixelDelta().y();
            if (delta != 0) {
                emit canvas()->zoomWheelRequested(delta, wheel->globalPosition());
                wheel->accept();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::setZoom(qreal zoom, std::optional<QPointF> viewportAnchor)
{
    auto* scroll = scrollArea();
    auto* viewport = scroll->viewport();
    const QPointF anchor = viewportAnchor.value_or(QPointF(viewport->rect().center()));
    const auto paper = canvas()->widgetToPaper(canvas()->mapFrom(viewport, anchor));
    canvas()->setZoom(zoom);
    const auto delta = canvas()->mapTo(viewport, canvas()->paperToWidget(paper)) - anchor;
    auto* horizontal = scroll->horizontalScrollBar();
    auto* vertical = scroll->verticalScrollBar();
    horizontal->setValue(horizontal->value() + qRound(delta.x()));
    vertical->setValue(vertical->value() + qRound(delta.y()));
    canvas()->refreshInputMethod();
}

void MainWindow::showZoom(qreal zoom)
{
    const int percent = qRound(zoom * 100);
    const QSignalBlocker blocker(m_zoomSlider);
    m_zoomSlider->setValue(percent);
    m_zoomLabel->setText(tr("缩放：%1%").arg(percent));
    showPageNumber();
}

void MainWindow::showPageNumber()
{
    auto* viewport = scrollArea()->viewport();
    const auto center = canvas()->mapFrom(viewport, QPointF(viewport->rect().center()));
    const int page = canvas()->pageNumberNear(canvas()->widgetToPaper(center).y());
    m_pageLabel->setText(tr("第 %1 / %2 页").arg(page).arg(canvas()->pageCount()));
}

void MainWindow::updateLayoutStatus(const editor::data::LayoutResult& result)
{
    const auto& page = result.pageRect;
    const auto& bounds = result.layoutBounds;
    QStringList parts;
    const auto append = [&parts](qreal amount, const QString& direction) {
        if (amount > 0.5)
            parts.append(QStringLiteral("%1 %2 px").arg(direction).arg(qRound(amount)));
    };
    if (page.isValid() && bounds.isValid()) {
        append(bounds.bottom() - page.bottom(), tr("向下"));
        append(bounds.right() - page.right(), tr("向右"));
        append(page.left() - bounds.left(), tr("向左"));
        append(page.top() - bounds.top(), tr("向上"));
    }
    m_overflowLabel->setText(parts.isEmpty() ? tr("无溢出") : tr("溢出：%1").arg(parts.join(tr("，"))));
    const QString state = parts.isEmpty() ? QStringLiteral("ok") : QStringLiteral("warn");
    if (m_overflowLabel->property("state").toString() != state) {
        m_overflowLabel->setProperty("state", state);
        m_overflowLabel->style()->unpolish(m_overflowLabel);
        m_overflowLabel->style()->polish(m_overflowLabel);
    }
}
