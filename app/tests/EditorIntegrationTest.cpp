#include "CanvasWidget.h"
#include "EditorIntegration.h"
#include "MainWindow.h"
#include "PageCanvasGeometry.h"
#include "TestFixtures.h"
#include "TextBoundary.h"
#include "ZipWriter.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFontComboBox>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStringList>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWheelEvent>

#include <algorithm>

namespace {

namespace app = editor::app;
namespace data = editor::data;
namespace edit = editor::interaction;
namespace io = editor::io;

void check(bool ok, const char* message)
{
    if (!ok)
        qFatal("%s", message);
}

const data::TextContent& currentText(app::EditorSession& session)
{
    const auto* text = edit::findTextContent(session.snapshot(), session.state().caret.containerId);
    check(text != nullptr, "Expected an active text container");
    return *text;
}

QAction& action(MainWindow& window, const char* name)
{
    auto* result = window.findChild<QAction*>(QString::fromLatin1(name));
    check(result != nullptr, name);
    return *result;
}

void sendKey(QWidget& input, int key, Qt::KeyboardModifiers mods = {}, const QString& text = {})
{
    QKeyEvent event(QEvent::KeyPress, key, mods, text);
    QApplication::sendEvent(&input, &event);
}

void sendMouse(QWidget& input, QEvent::Type type, QPointF point, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, point, input.mapToGlobal(point), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&input, &event);
}

void clickAt(QWidget& input, QPointF point)
{
    sendMouse(input, QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton);
    sendMouse(input, QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton);
}

QRectF cursorRectangle(QWidget& input)
{
    QInputMethodQueryEvent query(Qt::ImCursorRectangle);
    QApplication::sendEvent(&input, &query);
    return query.value(Qt::ImCursorRectangle).toRectF();
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), "Expected a DOCX file");
    return file.readAll();
}

QByteArray readDocumentXml(const QString& path)
{
    const auto package = readFile(path);
    QByteArray xml;
    QStringList issues;
    check(io::zip::verifyArchive(package).isEmpty() &&
          io::zip::extractEntry(package, QStringLiteral("word/document.xml"), &xml, &issues),
          "Export did not produce a valid DOCX package");
    return xml;
}

void chooseFile(MainWindow& window, const QString& path)
{
    QTimer::singleShot(0, &window, [path] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        check(dialog != nullptr, "Expected the file dialog");
        dialog->selectFile(path);
        QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
    });
}

void testParagraphLayout(MainWindow& window, app::EditorSession& session, QWidget& input)
{
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("AB"));
    sendKey(input, Qt::Key_Return);
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("CD"));
    sendKey(input, Qt::Key_Home, Qt::ControlModifier);

    const auto combos = window.findChild<QToolBar*>(QStringLiteral("mainToolBar"))->findChildren<QComboBox*>();
    const auto role = std::find_if(combos.begin(), combos.end(), [](QComboBox* combo) {
        return combo->findData(-1) >= 0 && combo->findData(2) >= 0;
    });
    check(role != combos.end(), "Missing the paragraph style control");
    auto* size = window.findChild<QDoubleSpinBox*>();
    check(size != nullptr, "Missing the font size control");
    const auto font = [&] { return session.layout().textLayouts.front()->font(); };
    const int bodyPixels = font().pixelSize();
    const qreal bodyHeight = session.layout().textFragments.front().rect.height();

    (*role)->activated((*role)->findData(-1));
    const int titlePixels = font().pixelSize();
    check(titlePixels > bodyPixels && font().bold() && size->value() > 12,
          "The Title toolbar option did not change the laid-out text and displayed font size");
    (*role)->activated((*role)->findData(1));
    const int heading1Pixels = font().pixelSize();
    (*role)->activated((*role)->findData(2));
    check(titlePixels > heading1Pixels && heading1Pixels > font().pixelSize() &&
          font().pixelSize() > bodyPixels && font().bold(), "Heading levels did not change the laid-out text");
    (*role)->activated((*role)->findData(0));
    check(font().pixelSize() == bodyPixels && !font().bold() && size->value() == 12,
          "Restoring Body did not restore the inherited font");

    sendKey(input, Qt::Key_Right, Qt::ShiftModifier);
    size->setValue(72);
    const auto& layout = session.layout();
    check(layout.textFragments.size() == 2, "Expected two lines of text");
    const auto& large = layout.textFragments.front();
    const auto& normal = layout.textFragments.back();
    const auto largeLine = layout.textLayouts[large.layoutIndex]->lineAt(large.lineIndex);
    check(largeLine.height() > bodyHeight && large.rect.height() >= largeLine.height() &&
          normal.rect.height() == bodyHeight && normal.rect.top() >= large.rect.bottom(),
          "A large font must expand its line without clipping, overlapping or expanding the next line");

    auto wrapCase = editor::testing::makeLayoutCase(QStringLiteral("02"));
    auto& body = wrapCase.document.root.children.back();
    data::TextFormatSpan largeCharacter;
    largeCharacter.range = {0, 1};
    largeCharacter.style.fontSizePt = 72;
    body.text.formatSpans.push_back(largeCharacter);
    check(session.loadSnapshot(wrapCase.document), "Could not load the large text wrap case");
    const auto& wrapped = session.layout();
    const auto picture = std::find_if(wrapped.containers.begin(), wrapped.containers.end(), [](const auto& box) {
        return box.containerId == QStringLiteral("photo1");
    });
    check(picture != wrapped.containers.end(), "Missing the floating image box");
    bool tallRowReachedImage = false;
    for (const auto& fragment : wrapped.textFragments) {
        if (fragment.containerId != body.id)
            continue;
        check(!fragment.rect.intersects(picture->outerRect), "The expanded text row overlaps the floating image");
        if (fragment.sourceRange.start == 0)
            tallRowReachedImage = fragment.rect.top() < picture->outerRect.top() &&
                                  fragment.rect.bottom() > picture->outerRect.top();
    }
    check(tallRowReachedImage, "The first large character must wrap beside the image that starts below it");

    check(session.newDocument(), "Could not reset the document after testing paragraph layout");
}

void testWrapUsesCurrentRowHeight(app::EditorSession& session)
{
    auto doc = editor::testing::makeLayoutCase(QStringLiteral("02")).document;
    auto body = doc.root.children.back();
    auto picture = body.children.front();
    // The line separator starts a new visual row inside the same paragraph.
    body.children.clear();
    body.text.text = QStringLiteral("small\u2028BIG");
    data::ParagraphInfo paragraph;
    paragraph.range = {0, int(body.text.text.size())};
    body.text.paragraphs = {paragraph};
    body.text.formatSpans = {{{6, paragraph.range.end}, {}}};
    body.text.formatSpans.front().style.fontSizePt = 48;
    doc.root.children = {body};
    check(session.loadSnapshot(doc), "Could not load the mixed-height paragraph");
    check(session.layout().textFragments.size() == 2, "Expected two rows in a single paragraph");
    const QRectF firstRow = session.layout().textFragments.front().rect;
    const qreal secondHeight = session.layout().textFragments.back().rect.height();
    check(secondHeight > firstRow.height() + 1, "Expected the later row to be taller");

    picture.geometry.position = QPointF(0, firstRow.height() + 1);
    picture.geometry.margin = {};
    picture.geometry.padding = {};
    picture.image.displaySize = QSizeF(firstRow.width(), 32);
    doc.root.children.front().children.push_back(picture);
    check(session.loadSnapshot(doc), "Could not add a full-width image below the small row");
    const auto& wrapped = session.layout();
    check(wrapped.images.size() == 1 && wrapped.textFragments.size() == 2, "Expected one image and two text rows");
    check(wrapped.textFragments.front().rect == firstRow,
          "A tall later row must not make an earlier small row avoid the image");
    check(wrapped.textFragments.back().rect.top() >= wrapped.images.front().rect.bottom(),
          "The tall row must still avoid the image");
    check(wrapped.textFragments.front().sourceRange.end == wrapped.textFragments.back().sourceRange.start &&
          wrapped.textFragments.back().sourceRange.end == paragraph.range.end,
          "Retrying a blocked row lost or repeated text");

    // The second image appears only after the tall row grows, so the existing
    // left and right fragments need to be measured again as a single row.
    const qreal width = firstRow.width();
    picture.geometry.position = QPointF(width / 3, firstRow.height());
    picture.image.displaySize = QSizeF(width / 8, 42);
    auto lowerImage = picture;
    lowerImage.id = QStringLiteral("photo-lower");
    lowerImage.geometry.position = QPointF(width * 2 / 3, firstRow.height() + 32);
    auto& retryBody = doc.root.children.front();
    retryBody.children = {picture, lowerImage};
    retryBody.text.text = QStringLiteral("small\u2028W ") + QStringLiteral("word ").repeated(40);
    retryBody.text.paragraphs.front().range.end = int(retryBody.text.text.size());
    retryBody.text.formatSpans.front().range = {6, 7};
    check(session.loadSnapshot(doc), "Could not load the split-row retry case");
    const auto& split = session.layout();
    check(split.images.size() == 2 && split.textFragments.front().rect == firstRow,
          "The preceding row must stay intact when a split row is retried");
    int next = 0;
    int tallFragments = 0;
    for (const auto& fragment : split.textFragments) {
        check(fragment.sourceRange.start == next, "Retrying multiple row fragments lost or repeated text");
        next = fragment.sourceRange.end;
        if (fragment.rect.top() == firstRow.bottom() && fragment.rect.height() > 32)
            ++tallFragments;
        for (const auto& entry : split.images)
            check(!fragment.rect.intersects(entry.rect), "A retried fragment overlaps one of its obstacles");
    }
    check(tallFragments >= 2 && next == retryBody.text.text.size(),
          "The tall row should still wrap around both images");
    check(session.newDocument(), "Could not reset after the wrap height test");
}

void testEditing(MainWindow& window, app::EditorSession& session, QWidget& input, const QTemporaryDir& output)
{
    const auto firstId = session.state().caret.containerId;
    check(currentText(session).text.isEmpty() && cursorRectangle(input).isValid(),
          "The blank document must accept input at offset zero");

    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("AB"));
    sendKey(input, Qt::Key_Home);
    sendKey(input, Qt::Key_Right, Qt::ShiftModifier);
    check(session.state().selection && session.state().selection->range.end == 1,
          "Shift+Right did not select the first character");
    sendKey(input, Qt::Key_X, Qt::ControlModifier);
    check(currentText(session).text == QStringLiteral("B") &&
          QApplication::clipboard()->text() == QStringLiteral("A"), "Cut must update both text and clipboard");
    sendKey(input, Qt::Key_V, Qt::ControlModifier);
    check(currentText(session).text == QStringLiteral("AB"), "Paste did not restore the original text");

    action(window, "actionSelectAll").trigger();
    QApplication::clipboard()->clear();
    action(window, "actionCopy").trigger();
    check(QApplication::clipboard()->text() == QStringLiteral("AB") &&
          currentText(session).text == QStringLiteral("AB"), "The Copy menu did not copy the selection");
    action(window, "actionCut").trigger();
    check(currentText(session).text.isEmpty(), "The Cut menu did not remove the selection");
    action(window, "actionPaste").trigger();
    check(currentText(session).text == QStringLiteral("AB"), "The Paste menu did not restore the text");

    action(window, "actionSelectAll").trigger();
    action(window, "actionBold").trigger();
    sendKey(input, Qt::Key_B, Qt::ControlModifier);
    check(!session.currentStyle().bold, "Ctrl+B must turn off bold applied by the menu");
    sendKey(input, Qt::Key_B, Qt::ControlModifier);
    check(session.currentStyle().bold, "Ctrl+B must turn bold back on");
    auto* size = window.findChild<QDoubleSpinBox*>();
    check(size != nullptr, "Missing the original font size control");
    size->setValue(15);

    QTimer::singleShot(0, &window, [] {
        auto* dialog = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
        check(dialog != nullptr, "Expected the color dialog");
        dialog->setCurrentColor(QColor(32, 64, 96));
        dialog->accept();
    });
    action(window, "actionTextColor").trigger();
    const auto& spans = currentText(session).formatSpans;
    check(spans.size() == 1 && spans.front().style.bold.value_or(false) &&
          spans.front().style.fontSizePt == 15 && spans.front().style.color == QColor(32, 64, 96),
          "The toolbar did not update the selection format");

    const auto combos = window.findChild<QToolBar*>(QStringLiteral("mainToolBar"))->findChildren<QComboBox*>();
    const auto foundRole = std::find_if(combos.begin(), combos.end(), [](QComboBox* combo) {
        return !qobject_cast<QFontComboBox*>(combo);
    });
    check(foundRole != combos.end(), "Missing the original paragraph control");
    auto* role = *foundRole;
    role->activated(role->findData(2));
    check(currentText(session).paragraphs.front().headingLevel == 2 &&
          currentText(session).paragraphs.front().role == data::ParagraphRole::Heading,
          "The paragraph toolbar did not set Heading 2");

    const auto path = output.filePath(QStringLiteral("edited.docx"));
    chooseFile(window, path);
    action(window, "actionExportWord").trigger();
    const auto xml = readDocumentXml(path);
    check(xml.contains("<w:pStyle w:val=\"Heading2\"/>") && xml.contains(">AB</w:t>"),
          "The menu did not export the current text and paragraph role");
    check(window.statusBar()->currentMessage().startsWith(QStringLiteral("已导出")), "Missing export status");

    QTimer::singleShot(0, &window, [] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        check(dialog != nullptr, "Expected the DOCX path dialog");
        dialog->reject();
    });
    action(window, "actionExportWord").trigger();

    QTimer::singleShot(0, &window, [] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        check(box != nullptr, "Expected the unsaved changes confirmation dialog");
        box->button(QMessageBox::Discard)->click();
    });
    action(window, "actionNew").trigger();
    check(session.state().caret.containerId != firstId && currentText(session).text.isEmpty() &&
          session.layout().documentRevision == session.snapshot().revision,
          "New must replace the document and reset its caret and layout");
}

void testInsertImages(MainWindow& window, app::EditorSession& session, QWidget& input, const QTemporaryDir& output)
{
    check(session.newDocument(), "Could not create a document for image insertion");
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("正文围绕图片继续排版。").repeated(20));
    sendKey(input, Qt::Key_Home, Qt::ControlModifier);
    const auto body = session.state().caret.containerId;

    const auto imagePath = output.filePath(QStringLiteral("插图.png"));
    QImage image(220, 100, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    check(image.save(imagePath), "Could not generate the source PNG");

    chooseFile(window, imagePath);
    action(window, "actionInsertFloatingImage").trigger();
    const auto& root = session.snapshot().root;
    check(root.children.size() == 1 && root.children.front().children.size() == 1,
          "The floating image menu did not add a child to the body");
    const auto& floating = root.children.front().children.front();
    check(floating.placement == data::PlacementMode::Floating && session.layout().images.size() == 1,
          "The imported image was not rendered as a floating obstacle");
    const auto placed = session.layout().images.front().rect;
    const auto& fragments = session.layout().textFragments;
    check(std::any_of(fragments.begin(), fragments.end(), [&](const auto& item) {
        return item.containerId == body && item.rect.top() >= placed.top()
            && item.rect.bottom() <= placed.bottom() && item.rect.right() < placed.left();
    }), "The actual layout has no text beside the imported image");
    const auto resource = floating.image.resourceId;

    edit::EditAction bold;
    bold.kind = edit::EditActionKind::SetCharFormat;
    bold.charStyle.bold = true;
    session.action(bold);
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("图文"));
    chooseFile(window, imagePath);
    action(window, "actionInsertImage").trigger();
    check(session.snapshot().root.children.size() == 2 &&
          session.snapshot().root.children.back().placement == data::PlacementMode::Flow &&
          session.snapshot().root.children.back().image.resourceId == resource &&
          session.snapshot().resources.size() == 1, "Flow insertion did not reuse the same original image");
    check(session.layout().images.size() == 2 && session.layout().documentRevision == session.snapshot().revision,
          "Adding the flow image did not refresh the layout");

    const auto path = output.filePath(QStringLiteral("inserted-images.docx"));
    check(session.exportTo(path).ok(), "The document with the imported images could not be exported");
    const auto xml = readDocumentXml(path);
    check(xml.contains("<wp:wrapSquare") && xml.contains("<wp:inline"), "DOCX lost an image placement mode");

    const auto revision = session.snapshot().revision;
    check(!session.insertImage(output.filePath(QStringLiteral("missing.png")), data::PlacementMode::Flow)
          && revision == session.snapshot().revision, "A failed import changed the document");
}

void testFontSelection(MainWindow& window, app::EditorSession& session, QWidget& input)
{
    auto* font = window.findChild<QFontComboBox*>();
    check(font && font->lineEdit(), "Missing the editable font selector");
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("ABC"));
    action(window, "actionSelectAll").trigger();

    const auto revision = session.snapshot().revision;
    const auto unknownFamily = QStringLiteral("Unknown Editor Font");
    font->setEditText(unknownFamily);
    sendKey(*font->lineEdit(), Qt::Key_Return);
    check(session.snapshot().revision == revision && font->findText(unknownFamily) == -1,
          "An unknown font must not change the document or be added to the list");

    const int courier = font->findText(QStringLiteral("Courier New"));
    const int arial = font->findText(QStringLiteral("Arial"));
    // The offscreen font database may not provide the Windows fonts.
    if (courier >= 0 && arial >= 0) {
        font->setFocus();
        font->setEditText(font->itemText(courier));
        check(session.snapshot().revision == revision, "Typing a font name must not change the document");
        sendKey(*font->lineEdit(), Qt::Key_Return);
        check(currentText(session).formatSpans.size() == 1 &&
              currentText(session).formatSpans.front().style.fontFamily == font->itemText(courier),
              "Confirming a font name must apply it to the selected text");

        sendKey(input, Qt::Key_End);
        font->setFocus();
        font->setCurrentIndex(arial);
        font->activated(arial);
        check(window.focusWidget() == &input, "Font confirmation must return focus to the editor");
        sendKey(input, Qt::Key_unknown, {}, QStringLiteral("Z"));
        check(currentText(session).text == QStringLiteral("ABCZ") &&
              currentText(session).formatSpans.size() == 2 &&
              currentText(session).formatSpans.back().style.fontFamily == font->itemText(arial),
              "Text entered after choosing a font must use that font");
    }
    check(session.newDocument(), "Could not reset the document after the font test");
}

void testIme(app::EditorSession& session, QWidget& input)
{
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("ab"));
    const auto revision = session.snapshot().revision;
    const auto before = cursorRectangle(input);
    QInputMethodEvent preedit(QStringLiteral("ni"), {{QInputMethodEvent::Cursor, 2, 1, {}}});
    QApplication::sendEvent(&input, &preedit);
    check(session.snapshot().revision == revision && currentText(session).text == QStringLiteral("ab") &&
          cursorRectangle(input).x() > before.x(), "Preedit must move the candidate anchor without editing text");

    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("你"), -2, 2);
    QApplication::sendEvent(&input, &commit);
    check(currentText(session).text == QStringLiteral("你") && session.state().preedit.text.isEmpty(),
          "IME commit must replace its requested range once");
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("👩‍💻"));
    sendKey(input, Qt::Key_Backspace);
    check(currentText(session).text == QStringLiteral("你"), "Backspace split a grapheme cluster");
}

void testRejectedBatch()
{
    app::EditorSession session;
    edit::EditAction format;
    format.kind = edit::EditActionKind::SetCharFormat;
    format.charStyle.fontSizePt = -1;
    session.action(format);
    const auto revision = session.snapshot().revision;
    check(!session.key({Qt::Key_A, Qt::NoModifier, QStringLiteral("a")}, {}) &&
          session.snapshot().revision == revision && session.state().caret.offset == 0 &&
          currentText(session).text.isEmpty(), "A failed format request must roll back the insertion");
}

void testRealLayouts(MainWindow& window, app::EditorSession& session, QWidget& input, const QTemporaryDir& output)
{
    auto* canvas = window.findChild<CanvasWidget*>(QStringLiteral("canvas"));
    auto* scroll = window.findChild<QScrollArea*>(QStringLiteral("scrollArea"));
    check(canvas != nullptr && scroll != nullptr, "Expected the canvas and scroll area from MainWindow.ui");

    for (const auto* id : {"02", "03"}) {
        check(session.loadSnapshot(editor::testing::makeLayoutCase(QString::fromLatin1(id)).document),
              "Failed to load the image wrap case");
        const auto& image = session.layout().images.front().rect;
        const auto& fragments = session.layout().textFragments;
        const auto onRow = [&](const auto& fragment) {
            return fragment.containerId == QStringLiteral("body") &&
                fragment.rect.center().y() > image.top() && fragment.rect.center().y() < image.bottom();
        };
        const auto left = std::find_if(fragments.begin(), fragments.end(), [&](const auto& fragment) {
            return onRow(fragment) && fragment.rect.right() <= image.left();
        });
        const auto right = std::find_if(fragments.begin(), fragments.end(), [&](const auto& fragment) {
            return onRow(fragment) && fragment.rect.left() >= image.right();
        });
        check(left != fragments.end() && right != fragments.end(), "Missing wrap fragments on either side of an image");
        const auto startPoint = canvas->paperToWidget(left->rect.center());
        const auto endPoint = canvas->paperToWidget(right->rect.center());
        int pointerUpdates = 0;
        const auto pointerConnection = QObject::connect(canvas, &CanvasWidget::pointerMoved, &window,
            [&pointerUpdates] { ++pointerUpdates; });
        sendMouse(input, QEvent::MouseMove, startPoint, Qt::NoButton, Qt::NoButton);
        QObject::disconnect(pointerConnection);
        check(pointerUpdates == 1, "Moving the mouse should update the paper coordinates once");

        sendMouse(input, QEvent::MouseButtonPress, startPoint, Qt::LeftButton, Qt::LeftButton);
        sendMouse(input, QEvent::MouseMove, endPoint, Qt::NoButton, Qt::LeftButton);
        sendMouse(input, QEvent::MouseButtonRelease, endPoint, Qt::LeftButton, Qt::NoButton);
        check(session.state().caret.containerId == QStringLiteral("body") &&
              session.state().selection && session.state().selection->rects.size() >= 2,
              "Dragging across the image did not select one source text range");
        sendMouse(input, QEvent::MouseButtonPress, endPoint, Qt::LeftButton, Qt::LeftButton);
        const int anchor = session.state().caret.offset;
        sendMouse(input, QEvent::MouseMove, startPoint, Qt::NoButton, Qt::LeftButton);
        sendMouse(input, QEvent::MouseButtonRelease, startPoint, Qt::LeftButton, Qt::NoButton);
        const int dragEnd = session.state().caret.offset;
        sendKey(input, Qt::Key_Right, Qt::ShiftModifier);
        check(session.state().selectionAnchor == anchor && session.state().caret.offset > dragEnd,
              "Shift+Right lost the anchor after a reverse drag");
        const auto path = output.filePath(QStringLiteral("wrapped-%1.docx").arg(QString::fromLatin1(id)));
        check(session.exportTo(path).ok() && readDocumentXml(path).contains("<wp:wrapSquare"),
              "Export did not keep the image wrap");
    }

    check(session.loadSnapshot(editor::testing::makeLayoutCase(QStringLiteral("06")).document),
          "Failed to load the floating note");
    const auto& fragments = session.layout().textFragments;
    const auto note = std::find_if(fragments.begin(), fragments.end(), [](const auto& fragment) {
        return fragment.containerId == QStringLiteral("note");
    });
    check(note != fragments.end(), "Missing floating note text");
    action(window, "actionZoomIn").trigger();
    clickAt(input, canvas->paperToWidget(note->rect.center()));
    check(session.state().caret.containerId == QStringLiteral("note") && cursorRectangle(input).isValid(),
          "Zoomed mouse input did not locate the floating note");

    check(session.loadSnapshot(editor::testing::makeLayoutCase(QStringLiteral("08")).document),
          "Failed to load the overflow case");
    const auto& pages = session.pagedLayout();
    check(pages.pages.size() > 1 && canvas->pageCount() == static_cast<int>(pages.pages.size()),
          "The paged canvas must show the continuation of the old single-page overflow case");
    const auto lastPaper = editor::ui::canvasPageRect(pages, pages.pages.size() - 1);
    check(canvas->paperToWidget(lastPaper.bottomRight()).y() < canvas->height(),
          "The canvas must include the entire last page");
    const auto path = output.filePath(QStringLiteral("overflow.docx"));
    const auto overflowExport = session.exportTo(path);
    check(overflowExport.ok() && QFile::exists(path),
          "Paged export must succeed for case 08 once the floating image flows to page 2");
    check(readDocumentXml(path).contains("<wp:anchor"),
          "Paged export of case 08 must contain the floating image anchor");
}

void testRibbonAndZoom(MainWindow& window, app::EditorSession& session)
{
    auto& canvas = *window.canvas();
    auto* tabs = window.findChild<QTabBar*>(QStringLiteral("ribbonTabs"));
    auto* pages = window.findChild<QStackedWidget*>(QStringLiteral("ribbonPages"));
    auto* slider = window.findChild<QSlider*>(QStringLiteral("zoomSlider"));
    auto* exportButton = window.findChild<QToolButton*>(QStringLiteral("exportButton"));
    check(tabs && pages && slider && exportButton && tabs->count() == 3,
          "The ribbon, export button and zoom slider must be present");
    check(exportButton->defaultAction() == &action(window, "actionExportWord") &&
          !exportButton->icon().pixmap(16, 16).isNull(), "The export button must share a visible action");
    tabs->setCurrentIndex(1);
    check(pages->currentIndex() == 1, "The Insert tab must show the insertion tools");
    tabs->setCurrentIndex(2);
    check(pages->currentIndex() == 2, "The View tab must show the view tools");
    tabs->setCurrentIndex(0);

    check(session.newDocument(), "Could not prepare the ribbon test");
    sendKey(canvas, Qt::Key_unknown, {}, QStringLiteral("ABCDEFGH"));
    sendKey(canvas, Qt::Key_E, Qt::ControlModifier);
    check(session.currentParagraph()->format.alignment == data::ParagraphAlignment::Center &&
          action(window, "actionAlignCenter").isChecked(),
          "The canvas Ctrl+E shortcut must apply and display paragraph alignment");
    sendKey(canvas, Qt::Key_E, Qt::ControlModifier);
    check(action(window, "actionAlignCenter").isChecked(),
          "Clicking the active alignment must leave it selected");

    for (const auto key : {Qt::Key_E, Qt::Key_R}) {
        sendKey(canvas, key, Qt::ControlModifier);
        const auto& result = session.layout();
        const auto& fragment = result.textFragments.front();
        const auto line = result.textLayouts.at(fragment.layoutIndex)->lineAt(fragment.lineIndex);
        const auto start = canvas.paperToWidget({line.cursorToX(line.textStart() + 2), fragment.rect.center().y()});
        const auto end = canvas.paperToWidget({line.cursorToX(line.textStart() + 5), fragment.rect.center().y()});

        clickAt(canvas, start);
        check(session.state().caret.offset == 2 && qAbs(cursorRectangle(canvas).left() - start.x()) < 1.0,
              "Click and IME cursor must agree with the glyph position on a centered or right-aligned line");
        sendMouse(canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        sendMouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        sendMouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
        const auto& selection = session.state().selection;
        check(selection && selection->range.start == 2 && selection->range.end == 5 &&
              selection->rects.size() == 1 &&
              qAbs(canvas.paperToWidget(selection->rects.front().topLeft()).x() - start.x()) < 1.0 &&
              qAbs(canvas.paperToWidget(selection->rects.front().topRight()).x() - end.x()) < 1.0,
              "The canvas selection must cover the glyphs on a centered or right-aligned line");
    }

    slider->setValue(200);
    QApplication::processEvents();
    auto* scroll = window.scrollArea();
    auto* viewport = scroll->viewport();
    scroll->horizontalScrollBar()->setValue(180);
    scroll->verticalScrollBar()->setValue(220);
    const QPointF point(260, 180);
    const auto paper = canvas.widgetToPaper(canvas.mapFrom(viewport, point));
    QWheelEvent wheel(point, viewport->mapToGlobal(point), {}, QPoint(0, 120), Qt::NoButton,
                      Qt::ControlModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(viewport, &wheel);
    QApplication::processEvents();
    const auto after = canvas.widgetToPaper(canvas.mapFrom(viewport, point));
    check(qRound(canvas.zoom() * 100) == 220 && slider->value() == 220 &&
          (after - paper).manhattanLength() < 1.0,
          "Ctrl+wheel must zoom once, keep the cursor anchor, and update the slider");
    action(window, "actionZoomActual").trigger();
    check(slider->value() == 100, "Actual Size must update the slider");
}

void testPagedEditing(MainWindow& window, app::EditorSession& session, const QTemporaryDir& output)
{
    auto& canvas = *window.canvas();
    action(window, "actionZoomActual").trigger();
    check(session.newDocument(), "Could not create the paged editing fixture");
    auto snapshot = session.snapshot();
    snapshot.page.size = QSizeF(540, 460);
    snapshot.page.margins = QMarginsF(30, 30, 30, 30);
    check(session.loadSnapshot(snapshot) && canvas.pageCount() == 1, "An empty document must display one paper");

    QStringList rows;
    for (int i = 1; i <= 40; ++i)
        rows.append(QStringLiteral("Row %1  ABCDEFGHIJKLMNOP").arg(i, 2, 10, QLatin1Char('0')));
    sendKey(canvas, Qt::Key_unknown, {}, rows.join(QLatin1Char('\n')));
    check(session.pagedLayout().pages.size() == 3 && canvas.pageCount() == 3,
          "Typing forty rows must fill three pages");
    auto* pageLabel = window.findChild<QLabel*>(QStringLiteral("pageStatus"));
    check(pageLabel && pageLabel->text().contains(QStringLiteral("/ 3")), "The page count must reach the status bar");

    const auto& pages = session.pagedLayout();
    const auto first = pages.pages[0].textFragments.back();
    const auto second = pages.pages[1].textFragments.front();
    const auto target = pages.pages[1].textFragments.at(3);
    const auto offset = editor::ui::pageOffset(pages, 1);

    const auto pointAt = [&](const data::TextFragment& fragment, std::size_t pageIndex, int inside) {
        const auto& result = session.pagedLayout();
        const auto line = result.textLayouts.at(fragment.layoutIndex)->lineAt(fragment.lineIndex);
        QPointF paper(line.cursorToX(line.textStart() + inside), fragment.rect.center().y());
        return canvas.paperToWidget(paper + editor::ui::pageOffset(result, pageIndex));
    };
    auto* scroll = window.scrollArea();
    const auto targetWidget = pointAt(target, 1, 3);
    scroll->ensureVisible(qRound(targetWidget.x()), qRound(targetWidget.y()));
    clickAt(canvas, targetWidget);
    check(session.state().caret.offset == target.sourceRange.start + 3 &&
          qAbs(cursorRectangle(canvas).center().y() - targetWidget.y()) < 1.0,
          "Page-two click and caret must resolve to the displayed glyph");
    const QString marker = QStringLiteral("分页实测");
    QInputMethodEvent preedit(marker, {});
    QApplication::sendEvent(&canvas, &preedit);
    check(session.state().preedit.text == marker &&
          qAbs(cursorRectangle(canvas).center().y() - targetWidget.y()) < 2.0,
          "The candidate caret must stay on the selected line on page two");
    QInputMethodEvent commit;
    commit.setCommitString(marker);
    QApplication::sendEvent(&canvas, &commit);
    check(currentText(session).text.indexOf(marker) == target.sourceRange.start + 3 &&
          session.state().caret.offset == target.sourceRange.start + 3 + marker.size() &&
          canvas.pageNumberNear(session.state().caret.rect.center().y()) == 2,
          "IME must write at the click and move the visible caret to the end of the committed text");

    const auto beforeBreak = pointAt(first, 0, 3);
    const auto afterBreak = pointAt(second, 1, 3);
    clickAt(canvas, afterBreak);
    sendKey(canvas, Qt::Key_Up);
    check(qAbs(session.state().caret.rect.top() - first.rect.top()) < 1.0,
          "Up from the first row of page two must cross the page gap");
    sendKey(canvas, Qt::Key_Down);
    check(qAbs(session.state().caret.rect.top() - (second.rect.top() + offset.y())) < 1.0,
          "Down from the last row of page one must return to page two");

    sendMouse(canvas, QEvent::MouseButtonPress, beforeBreak, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, afterBreak, Qt::NoButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, afterBreak, Qt::LeftButton, Qt::NoButton);
    const auto& selection = session.state().selection;
    check(selection && selection->range.start == first.sourceRange.start + 3 &&
          selection->range.end == second.sourceRange.start + 3 && selection->rects.size() == 2 &&
          canvas.pageNumberNear(selection->rects.front().center().y()) == 1 &&
          canvas.pageNumberNear(selection->rects.back().center().y()) == 2,
          "Dragging across a page break must select one source range with geometry on both pages");

    const auto path = output.filePath(QStringLiteral("paginated.docx"));
    check(session.exportTo(path).ok() && readDocumentXml(path).contains(marker.toUtf8()),
          "Text spanning the display pages must export to an editable DOCX paragraph stream");

    auto* viewport = scroll->viewport();
    const QPointF center(viewport->rect().center());
    const auto centerY = [&] { return canvas.widgetToPaper(canvas.mapFrom(viewport, center)).y(); };
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum() / 2);
    check(canvas.pageNumberNear(centerY()) == 2, "The zoom anchor fixture must start on page two");
    const auto beforeZoom = centerY();
    action(window, "actionZoomIn").trigger();
    check(qAbs(centerY() - beforeZoom) < 2.0, "Zoom must retain the page-two scroll anchor");
    action(window, "actionZoomActual").trigger();

    sendKey(canvas, Qt::Key_A, Qt::ControlModifier);
    sendKey(canvas, Qt::Key_Backspace);
    check(currentText(session).text.isEmpty() && canvas.pageCount() == 1 &&
          pageLabel->text().contains(QStringLiteral("/ 1")),
          "Deleting the document text must reflow from three pages to one");

    sendKey(canvas, Qt::Key_unknown, {}, QStringLiteral("long paragraph wraps on multiple pages ").repeated(75));
    const auto& wrapped = session.pagedLayout();
    check(wrapped.pages.size() >= 2, "Boundary fixture must wrap one paragraph across pages");
    const auto& previous = wrapped.pages[0].textFragments.back();
    const auto& next = wrapped.pages[1].textFragments.front();
    check(previous.containerId == next.containerId && previous.sourceRange.end == next.sourceRange.start,
          "Both sides of the page break must share the same source offset");
    const auto laterY = next.rect.center().y() + editor::ui::pageOffset(wrapped, 1).y();
    const edit::Hit pageEnd{previous.containerId, previous.sourceRange.end, previous.rect.center().y()};
    const edit::Hit pageStart{next.containerId, next.sourceRange.start, laterY};
    session.select(pageEnd, pageEnd);
    check(canvas.pageNumberNear(session.state().caret.rect.center().y()) == 1,
          "The shared source offset must be drawn at the end of page one when selected there");
    session.select(pageStart, pageStart);
    check(canvas.pageNumberNear(session.state().caret.rect.center().y()) == 2,
          "The same source offset must be drawn at the beginning of page two when selected there");
}

void testObjectDragAndRichClipboard(MainWindow& window, app::EditorSession& session)
{
    auto& canvas = *window.canvas();
    check(session.newDocument(), "Could not prepare the clipboard test");
    sendKey(canvas, Qt::Key_unknown, {}, QStringLiteral("样式"));
    sendKey(canvas, Qt::Key_A, Qt::ControlModifier);
    sendKey(canvas, Qt::Key_B, Qt::ControlModifier);
    sendKey(canvas, Qt::Key_C, Qt::ControlModifier);
    check(QApplication::clipboard()->mimeData()->hasFormat(QString::fromLatin1(edit::kRichTextMimeType)),
          "Copy must place the editor's rich text on the system clipboard");
    sendKey(canvas, Qt::Key_End);
    sendKey(canvas, Qt::Key_V, Qt::ControlModifier);
    check(currentText(session).text == QStringLiteral("样式样式") &&
          edit::inspectSelectionStyle(session.snapshot(), session.state().caret.containerId, {2, 4}).bold == true,
          "Pasted text must keep its copied character style");

    auto* mime = new QMimeData;
    QImage picture(240, 160, QImage::Format_RGB32);
    picture.fill(Qt::blue);
    mime->setImageData(picture);
    QApplication::clipboard()->setMimeData(mime);
    sendKey(canvas, Qt::Key_V, Qt::ControlModifier);
    check(session.layout().images.size() == 1 && session.containerSelection().count() == 1,
          "Pasting a system image must add and select a real image");
    const auto id = session.containerSelection().selectedIds.front();
    const auto original = session.queryNode(id)->node.image;
    const auto start = canvas.paperToWidget(session.layout().images.front().rect.bottomLeft());
    const auto end = start + QPointF(-45, 36);
    const auto revision = session.snapshot().revision;
    const auto drag = [&] {
        sendMouse(canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        sendMouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        check(session.snapshot().revision == revision && session.displaySnapshot().revision != revision &&
              session.displayLayout().documentRevision == session.displaySnapshot().revision,
              "Drag must show a paired preview without editing the committed document");
    };
    drag();
    sendKey(canvas, Qt::Key_Escape);
    sendMouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
    check(session.displaySnapshot().revision == revision && session.queryNode(id)->node.image.displaySize == original.displaySize,
          "Escape must discard the drag without changing the image");

    drag();
    sendMouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
    const auto resized = session.queryNode(id)->node.image;
    check(session.snapshot().revision == revision + 1 &&
          resized.resourceId == original.resourceId && resized.displaySize.width() > original.displaySize.width(),
          "A successful resize must commit once and preserve the image resource");
    action(window, "actionUndo").trigger();
    check(session.queryNode(id)->node.image.displaySize == original.displaySize,
          "One undo must reverse the entire resize");
    action(window, "actionRedo").trigger();
    check(session.queryNode(id)->node.image.displaySize == resized.displaySize,
          "Redo must restore the resize");
}

void testSoftWrapCrossContainerAndEdgeCases(MainWindow& window, app::EditorSession& session, QWidget& input)
{
    auto& canvas = *window.canvas();
    action(window, "actionZoomActual").trigger();
    check(session.newDocument(), "Could not create document for soft-wrap navigation test");

    const auto firstBoxId = session.state().caret.containerId;
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("SoftWrapNavigationWord ").repeated(20));
    check(session.addContainer(data::ContainerType::Text, {}), "Could not add second text container");
    const auto secondBoxId = session.state().caret.containerId;
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("Second text box line ").repeated(10));

    std::vector<data::TextFragment> firstRows;
    std::vector<data::TextFragment> secondRows;
    for (const auto& f : session.layout().textFragments) {
        if (f.containerId == firstBoxId)
            firstRows.push_back(f);
        else if (f.containerId == secondBoxId)
            secondRows.push_back(f);
    }
    check(firstRows.size() >= 3 && secondRows.size() >= 2,
          "Expected multiple soft-wrapped rows in both text containers");

    const auto& penultimateRow = firstRows[firstRows.size() - 2];
    const auto& lastRow = firstRows.back();
    clickAt(input, canvas.paperToWidget(penultimateRow.rect.center()));
    check(session.state().caret.containerId == firstBoxId &&
          qAbs(session.state().caret.rect.top() - penultimateRow.rect.top()) < 1.0,
          "Click must place caret on the penultimate row of the first container");

    sendKey(input, Qt::Key_End);
    check(session.state().caret.offset == penultimateRow.sourceRange.end &&
          qAbs(session.state().caret.rect.top() - penultimateRow.rect.top()) < 1.0,
          "End on penultimate soft-wrapped row must keep visual caret on that row");

    sendKey(input, Qt::Key_Down);
    check(session.state().caret.containerId == firstBoxId &&
          qAbs(session.state().caret.rect.top() - lastRow.rect.top()) < 1.0,
          "Down after End on penultimate row must move to the last row of the same container");

    sendKey(input, Qt::Key_Down);
    check(session.state().caret.containerId == secondBoxId &&
          qAbs(session.state().caret.rect.top() - secondRows.front().rect.top()) < 1.0,
          "Down from the last row must cross to the first row of the next container");

    // 多段落非末段段尾样式回显应与该段末尾字符一致
    check(session.newDocument(), "Could not reset document for paragraph-end style check");
    const auto styleBoxId = session.state().caret.containerId;
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("AB\nCD"));
    session.select({styleBoxId, 0}, {styleBoxId, 2});
    action(window, "actionBold").trigger();
    session.select({styleBoxId, 2}, {styleBoxId, 2});
    session.select({styleBoxId, 4}, {styleBoxId, 4});
    // 清掉点击之前残留的 pendingCharStyle：通过新建快照重载测试纯文档态段尾回显
    const auto savedSnapshot = session.snapshot();
    check(session.loadSnapshot(savedSnapshot), "Could not reload multi-paragraph style fixture");
    session.select({styleBoxId, 2}, {styleBoxId, 2});
    check(session.currentStyle().bold && action(window, "actionBold").isChecked(),
          "Caret at the end of a bold first paragraph must reflect bold in currentStyle and toolbar");

    // 删除全部文本容器（空页面）后按键与全选不应产生无效编辑错误或脏选区
    session.selectContainer(styleBoxId);
    sendKey(input, Qt::Key_Delete);
    check(session.snapshot().root.children.empty() && session.state().caret.containerId.isEmpty(),
          "Deleting the sole text container must leave an empty page");
    action(window, "actionSelectAll").trigger();
    sendKey(input, Qt::Key_unknown, {}, QStringLiteral("x"));
    check(!session.state().selection.has_value() && session.snapshot().root.children.empty(),
          "Typing or SelectAll on an empty page must be ignored cleanly");
}

void testSaveAndLoad(MainWindow& window, app::EditorSession& session, const QTemporaryDir& output)
{
    // 使用带浮动图片的多页/单页文档做保存/重开往返测试。
    const auto source = editor::testing::makeLayoutCase(QStringLiteral("02")).document;
    check(session.loadSnapshot(source), "Could not load case 02 for save/load test");
    check(!session.isDirty(), "Freshly loaded snapshot must start clean");

    const QString savePath = output.filePath(QStringLiteral("roundtrip.qdoc"));
    check(session.saveAs(savePath).ok() && QFile::exists(savePath),
          "saveAs must write a valid .qdoc archive");
    check(session.currentFilePath() == savePath && !session.isDirty(),
          "saveAs must record file path and clear dirty state");
    check(window.windowTitle().contains(QStringLiteral("roundtrip.qdoc")),
          "Window title must display saved file name");

    // 破坏性清空当前会话后再打开保存的工程。
    check(session.newDocument(), "Could not reset document before opening saved file");
    check(session.openFile(savePath).ok(), "openFile must restore the saved .qdoc file");
    check(session.currentFilePath() == savePath && !session.isDirty(),
          "openFile must restore file path in clean state");
    check(session.snapshot().page.size == source.page.size &&
          session.snapshot().resources.size() == source.resources.size() &&
          session.snapshot().root.children.size() == source.root.children.size(),
          "openFile must preserve page settings, resources, and container tree");
    check(session.snapshot().root.children.back().text.text == source.root.children.back().text.text,
          "openFile must preserve exact text content");

    // 修改后应变为脏状态，并能通过 save() 覆盖保存；打开损坏文件必须报错。
    const auto bodyId = session.snapshot().root.children.back().id;
    session.select({bodyId, 0}, {bodyId, 0});
    editor::interaction::EditAction insertAct;
    insertAct.kind = editor::interaction::EditActionKind::InsertText;
    insertAct.text = QStringLiteral("新增：");
    check(session.action(insertAct), "Could not edit reopened document");
    check(session.isDirty(), "Editing after open must mark document dirty");
    check(window.windowTitle().contains(QStringLiteral("*")),
          "Window title must mark unsaved changes");
    check(session.save().ok() && !session.isDirty(), "save() must persist changes and clear dirty state");

    const QString badPath = output.filePath(QStringLiteral("corrupt.qdoc"));
    {
        QFile bad(badPath);
        check(bad.open(QIODevice::WriteOnly) && bad.write("not-a-zip") == 9,
              "Could not create corrupt archive fixture");
    }
    check(!session.openFile(badPath).ok(), "openFile must reject a corrupted .qdoc file");

    // 分页导出应能把修改并重新打开的文档正确导出为 DOCX。
    const QString docxPath = output.filePath(QStringLiteral("reopened.docx"));
    check(session.exportTo(docxPath).ok() &&
          QString::fromUtf8(readDocumentXml(docxPath)).contains(QStringLiteral("新增：")),
          "Paged export must work on a reopened document");

    // 校验跨页浮动对象的锚点挂在其所在页对应的段落中，而不是强行挂在第 0 段。
    const auto overflow = editor::testing::makeLayoutCase(QStringLiteral("08")).document;
    check(session.loadSnapshot(overflow), "Could not load case 08 for cross-page anchor test");
    const QString overflowDocx = output.filePath(QStringLiteral("case08-anchor.docx"));
    check(session.exportTo(overflowDocx).ok(), "Case 08 paged export failed");
    const QString overflowXml = QString::fromUtf8(readDocumentXml(overflowDocx));
    const auto anchorPos = overflowXml.indexOf(QStringLiteral("<wp:anchor"));
    const auto firstParaEnd = overflowXml.indexOf(QStringLiteral("</w:p>"));
    check(anchorPos > 0 && anchorPos > firstParaEnd,
          "Floating object placed on page 2 must be anchored after the first paragraph");
}

} // namespace

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    MainWindow window;
    app::EditorIntegration integration(window);
    window.show();
    QApplication::processEvents();
    auto* input = window.canvas();
    check(input != nullptr && !input->focusProxy() &&
          !input->findChild<QWidget*>(QStringLiteral("editorInput")),
          "The real canvas must receive input directly");

    const QTemporaryDir output(QApplication::applicationDirPath() + QStringLiteral("/editor-test-XXXXXX"));
    check(output.isValid(), "Could not create a temporary directory for DOCX files");
    auto& session = integration.session();
    testParagraphLayout(window, session, *input);
    testWrapUsesCurrentRowHeight(session);
    testEditing(window, session, *input, output);
    testFontSelection(window, session, *input);
    testIme(session, *input);
    testRejectedBatch();
    testInsertImages(window, session, *input, output);
    testRealLayouts(window, session, *input, output);
    testRibbonAndZoom(window, session);
    testObjectDragAndRichClipboard(window, session);
    testPagedEditing(window, session, output);
    testSoftWrapCrossContainerAndEdgeCases(window, session, *input);
    testSaveAndLoad(window, session, output);
    check(session.newDocument() &&
          session.exportTo(output.filePath(QStringLiteral("missing/failure.docx"))).status == io::DocxExportStatus::IoError,
          "An invalid export path must return an IO error");
    qInfo("Editor integration passed");
}
