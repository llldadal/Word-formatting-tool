#pragma once

#include "DocumentModule.h"
#include "DocumentStorage.h"
#include "ContainerDragEngine.h"
#include "DocxExportTypes.h"
#include "HitTest.h"
#include "LayoutResult.h"
#include "PagedLayout.h"
#include "RichClipboard.h"

#include <QHash>
#include <QMimeData>
#include <QObject>
#include <deque>

namespace editor::app {

class EditorSession : public QObject {
    Q_OBJECT

public:
    explicit EditorSession(QObject* parent = nullptr);

    bool newDocument();
    bool loadSnapshot(const data::DocumentSnapshot& snapshot);
    io::DocumentIoResult openFile(const QString& path);
    io::DocumentIoResult save();
    io::DocumentIoResult saveAs(const QString& path);
    const QString& currentFilePath() const { return currentFilePath_; }
    bool isDirty() const { return snapshot_.revision != savedRevision_; }
    std::optional<data::ContainerId> insertImage(const QString& path, data::PlacementMode placement);

    const data::DocumentSnapshot& snapshot() const { return snapshot_; }
    const data::LayoutResult& layout() const { return layout_; }
    const layout::v02::PagedLayoutResult& pagedLayout() const { return pagedLayout_; }
    const interaction::InteractionState& state() const { return state_; }
    data::TextStyle currentStyle() const;
    const data::ParagraphInfo* currentParagraph() const;
    interaction::SelectionStyleSummary currentSelectionStyle() const;
    interaction::ParagraphSelectionSummary currentParagraphSummary() const;
    bool setParagraphAlignment(data::ParagraphAlignment alignment);

    const interaction::ContainerSelectionState& containerSelection() const { return containerSelection_; }
    std::optional<document::Document::NodeInfo> queryNode(const data::ContainerId& id) const
    {
        return document_.queryNode(id);
    }
    void selectContainer(const data::ContainerId& id, bool multi = false);
    void clearContainerSelection();
    bool addContainer(data::ContainerType type, const data::ContainerId& parent);
    bool removeSelectedContainers();
    const data::DocumentSnapshot& displaySnapshot() const;
    const data::LayoutResult& displayLayout() const;
    const layout::v02::PagedLayoutResult& displayPagedLayout() const;
    bool previewDrag(const data::ContainerId& id, const interaction::DragDropPlan& plan,
                     const data::ContainerGeometry& geometry);
    void cancelDrag();
    bool commitDrag();

    bool canUndo() const { return !undoStack_.empty(); }
    bool canRedo() const { return !redoStack_.empty(); }
    bool undo();
    bool redo();
    std::unique_ptr<QMimeData> copySelection() const;
    std::unique_ptr<QMimeData> cutSelection();
    bool pasteFromMimeData(const QMimeData* mimeData);

    void select(const interaction::Hit& anchor, const interaction::Hit& focus);
    bool beginSelection(QPointF paperPoint, bool extendSelection);
    bool dragSelection(QPointF paperPoint);
    bool endSelection();
    bool key(const interaction::KeyInput& key, const QString& clipboardText);
    bool ime(const interaction::ImeInput& ime);
    bool action(const interaction::EditAction& action);
    io::DocxExportResult exportTo(const QString& path) const;

signals:
    void changed(bool layoutChanged);
    void documentMetaChanged();
    void clipboardRequested(const QString& text);
    void editRejected(const QString& reason);

private:
    void startDocument(document::Document document, const data::ContainerId& textId,
                       QString filePath = {});
    void setLayoutSnapshot(data::DocumentSnapshot snapshot);
    bool accept(interaction::InteractionOutput output);
    bool pasteRichText(const interaction::RichTextClipboardPayload& payload);
    bool pasteImage(const interaction::ImageClipboardPayload& payload);
    void recordUndo();
    void finishEdit();

    struct HistoryEntry {
        data::DocumentSnapshot snapshot;
        interaction::InteractionState state;
        interaction::ContainerSelectionState containers;
    };
    bool restoreHistory(std::deque<HistoryEntry>& source, std::deque<HistoryEntry>& destination);

    struct DragPreview {
        document::Document document;
        data::DocumentSnapshot snapshot;
        data::LayoutResult layout;
        layout::v02::PagedLayoutResult pages;
    };

    document::Document document_;
    data::DocumentSnapshot snapshot_;
    data::LayoutResult layout_;
    layout::v02::PagedLayoutResult pagedLayout_;
    interaction::InteractionState state_;
    interaction::ContainerSelectionState containerSelection_;
    std::optional<DragPreview> preview_;
    std::deque<HistoryEntry> undoStack_;
    std::deque<HistoryEntry> redoStack_;
    std::optional<interaction::Hit> dragAnchor_;
    QHash<QString, data::ResourceId> importedImages_;
    QString currentFilePath_;
    quint64 savedRevision_ = 0;
};

} // namespace editor::app
