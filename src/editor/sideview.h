#pragma once

#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <optional>

#include "imaging/adjustments.h"
#include "storedpreview.h"

class CatalogSession;
class OfflineOriginals;
class PhotoLibrary;

// The second pane beside the edited photo (issue #16): before/after, where Before is a fixed state of
// the open photo, or a reference photo pinned for the session. Each change of what the pane shows is
// one render off the UI thread, and a result for anything else is dropped. Nothing is saved.
class SideView : public QObject {
    Q_OBJECT
public:
    enum View { None = 0, Before = 1, Reference = 2 };
    // Before shows the open photo unedited, as a snapshot (value: its id), as a history step (value:
    // its number), or as another version of its file (value: that photo's key). A snapshot or step is
    // fixed when chosen; a version follows its own edits.
    enum BeforeKind { Unedited = 0, Snapshot = 1, Step = 2, Version = 3 };

    SideView(PhotoLibrary &library, CatalogSession &catalog, const OfflineOriginals &originals);

    int view() const { return m_view; }
    int beforeKind() const { return m_beforeKind; }
    QString referenceKey() const { return m_referenceKey; }
    // Whether the pane has something to show now: Before with an open photo, or a reference that
    // isn't the open photo.
    bool shown() const { return m_request.has_value(); }
    QImage image() const { return m_image; }
    bool loading() const { return m_loading; }
    int revision() const { return m_revision; }
    // What the pane shows, translated, such as "Before: unedited" or "Reference: photo.png".
    QString label() const;

    // Each returns false, changing nothing, when refused. Reference needs a pinned photo.
    bool setView(int view);
    bool setBefore(int kind, const QString &value);
    // Pins a photo by key; an empty key unpins it and leaves the reference view.
    bool setReference(const QString &key);
    // Follows the library: the open photo, its edits, and the pinned photo. A version chosen as Before
    // that's gone falls back to unedited; a pinned photo that's gone is unpinned. Before waits for the
    // open photo's decoded preview.
    void update();
    // Renders the side view again even when what it shows is unchanged, for a profile or look added
    // back to its store.
    void rerender();
    // Whether the photo shown develops through the profile or look with this store id.
    bool uses(const QString &id) const {
        return m_request && (m_request->source.edits.cameraProfile.id == id || m_request->source.edits.look.id == id);
    }
    // A new catalog: nothing pinned, no pane. Emits changed only if anything was shown or pinned.
    void reset();

signals:
    void changed();

private:
    struct Request {
        QString key;
        StoredPreviewSource source;
        // The open photo's decoded preview, shared with the main preview so both render alike; null
        // for a photo that must be read.
        QImage decoded;
        bool operator==(const Request &other) const {
            return key == other.key && source.path == other.source.path && source.id == other.source.id &&
                   source.size == other.source.size && source.oriented == other.source.oriented &&
                   source.edits == other.source.edits && decoded.cacheKey() == other.decoded.cacheKey();
        }
    };
    std::optional<Request> resolve();
    void render();

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    const OfflineOriginals &m_originals;
    int m_view = None;
    int m_beforeKind = Unedited;
    // A version's key; for a snapshot or step, its name or number for the label.
    QString m_beforeValue;
    // A snapshot's or step's edits, taken when chosen: later edits renumber steps (the history keeps
    // the last 100) and can delete or rename a snapshot, but the pane keeps what was chosen.
    Adjustments m_beforeEdits;
    // The photo the Before choice was made for; another open photo starts from unedited.
    QString m_beforeFor;
    QString m_referenceKey;
    std::optional<Request> m_request;
    QImage m_image;
    bool m_loading = false;
    bool m_rendering = false;
    int m_revision = 0;
    quint64 m_generation = 0;
};
