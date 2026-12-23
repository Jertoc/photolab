#pragma once

#include "catalog.h"
#include "photolistmodel.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QSize>
#include <QString>

// The open catalog's photos in library order, the selection, and the models the library views show.
// The generation counts catalog replacements, so workers can drop results from an earlier catalog.
class PhotoLibrary : public QObject {
public:
    // What import found beside the original, or that Photo Lab wrote it. Kept for this session only:
    // a photo loaded from the catalog is SidecarUnknown, and its recorded sidecar stamp tells
    // whether one was read or written.
    enum SidecarState { SidecarUnknown, SidecarNone, SidecarRead, SidecarUnreadable, SidecarWritten };

    struct Photo {
        QString path;
        QString id;
        QSize size;
        bool missing = false;
        bool changed = false;
        Culling culling;
        QList<Adjustments> history{Adjustments{}};
        int step = 0;
        Adjustments exported;
        // Whether the original decodes with a PNG's eXIf orientation (CatalogPhoto::pngExifOrientation).
        bool pngExifOrientation = false;
        // The user's title, caption, creator, copyright, capture-time override, and keywords;
        // empty when the catalog holds none. Edits aren't part of the adjustment history.
        PhotoMetadata metadata;
        // The file's own metadata as last read, nullopt until it has been. A failed read is
        // kept with readOk false, so it isn't retried until the original's fingerprint changes.
        std::optional<SourceMetadataRecord> source;
        SidecarState sidecarState = SidecarUnknown;
        // The sidecar's file name, when import found one or Photo Lab wrote one this session.
        QString sidecarName;
        // A write found a sidecar Photo Lab hadn't read or written, and wrote nothing. The hash is
        // that file's, which "Overwrite sidecar" must still find (empty when it couldn't be read).
        // For this session only.
        bool sidecarConflict = false;
        QString sidecarConflictSha256;
        // Named snapshots of the edits (issue #16), in order.
        QList<CatalogSnapshot> snapshots;
        // A virtual copy (issue #16): its original's id and its version name; empty for an original.
        QString copyOf;
        QString versionName;
        // The catalog held masks from a newer Photo Lab for the photo (issue #22), logged on load. The
        // edits keep them (Adjustments::unknownMasks); the Masks tab reads that. For this session.
        bool masksUnknown = false;
        const Adjustments &edits() const { return history[step]; }
        // What identifies the photo in the library and the UI: its catalog id, or its path when there
        // is no catalog. Several photos can share a file (issue #16), so never the path alone.
        QString key() const { return id.isEmpty() ? path : id; }
        // Adds edits as the next step, dropping any redo steps and the oldest beyond
        // CatalogHistory::maximumSteps.
        void pushEdits(const Adjustments &edits) {
            history.resize(step + 1);
            history.append(edits);
            ++step;
            const qsizetype excess = history.size() - CatalogHistory::maximumSteps;
            if (excess > 0) {
                history.remove(0, excess);
                step -= int(excess);
            }
        }
        CatalogHistory catalogHistory() const { return {history, step}; }
    };

    PhotoLibrary();

    const QList<Photo> &photos() const { return m_photos; }
    int count() const { return int(m_photos.size()); }
    bool contains(int row) const { return row >= 0 && row < m_photos.size(); }
    // A reference into the library, so changes to history and status stick. It stays valid until
    // the next replace or append.
    Photo &photo(int row) { return m_photos[row]; }
    const Photo &photo(int row) const { return m_photos[row]; }

    int selected() const { return m_selected; }
    void setSelected(int row) { m_selected = row; }
    // Only while a photo is selected.
    Photo &selectedPhoto() { return m_photos[m_selected]; }
    const Photo &selectedPhoto() const { return m_photos[m_selected]; }
    QString selectedId() const { return m_selected >= 0 ? m_photos[m_selected].id : QString(); }

    int generation() const { return m_generation; }
    // Counts only replacements of every photo (a catalog opened or restored), not the removes and
    // put-backs that move rows: work keyed by photo id rather than row stays valid across those.
    int photosGeneration() const { return m_photosGeneration; }
    // Replaces every photo, selects a row, rebuilds the photo model, and starts a new generation.
    void replace(QList<Photo> photos, int selected);
    // Replaces every photo with the catalog's, as replace does, and selects the catalog's saved
    // selection, or the first photo when that isn't found.
    void replaceFromCatalog(const CatalogContents &catalog);
    // Adds photos at the end of the library and of the photo model.
    void append(QList<Photo> photos);
    // Removes a photo (a virtual copy, issue #16). Later rows move up, so the generation advances and
    // row-bound work is dropped; the selection follows its photo, or is cleared if it was this one.
    void removeAt(int row);
    // Removes the photos at rows (any order; rows outside the library are ignored) as removeAt does, with
    // one rebuild of the photo model rather than one per photo (issue #244).
    void removeRows(QList<int> rows);
    // Puts photos back at their rows (issue #232), each pair a row in the library after the insertion and
    // its photo, in ascending rows; a row past the end appends. As removeAt, the generation advances and
    // the selection follows its photo.
    void insertAt(const QList<std::pair<int, Photo>> &photos);
    // Rebuilds the photo model from the photos, for example after a path changes.
    void rebuildModel();
    void setCulling(int row, const Culling &culling);
    // Replaces the photo's keywords and updates the photo model, so a keyword rule follows them.
    void setKeywords(int row, const QStringList &keywords);
    // What a library filter reads of the photo besides its culling and keywords (issue #234).
    static LibraryPhotoFacts facts(const Photo &photo);
    // Updates the photo model with the row's facts, or every row's, after its source metadata, capture
    // time override, or edits changed, so a metadata filter or the capture-time order follows them.
    void refreshFacts(int row);
    void refreshFacts();
    int rowForKey(const QString &key) const { return m_model->rowForKey(key); }
    // The first photo of this file, for checks on the file itself (import, relink).
    int rowForPath(const QString &path) const { return m_model->rowForPath(path); }

    // The catalog's keyword tree, ordered by keywordKey of each path, and its keyword sets (issue #236),
    // as loaded and as changed since. Photos name their keywords by path.
    const QList<CatalogKeyword> &keywordTree() const { return m_keywordTree; }
    QList<CatalogKeyword> &keywordTree() { return m_keywordTree; }
    const QList<CatalogKeywordSet> &keywordSets() const { return m_keywordSets; }
    QList<CatalogKeywordSet> &keywordSets() { return m_keywordSets; }
    // The synonyms of each keyword that has some, by keywordKey of its path, for an export.
    QHash<QString, QStringList> keywordSynonyms() const;

    PhotoListModel *model() const { return m_model; }
    LibraryPhotoModel &libraryModel() { return m_libraryModel; }
    const LibraryPhotoModel &libraryModel() const { return m_libraryModel; }
    MarkedPhotoModel &markedModel() { return m_markedModel; }

private:
    QList<Photo> m_photos;
    QList<CatalogKeyword> m_keywordTree;
    QList<CatalogKeywordSet> m_keywordSets;
    int m_selected = -1;
    int m_generation = 0;
    int m_photosGeneration = 0;
    PhotoListModel *m_model;
    LibraryPhotoModel m_libraryModel;
    MarkedPhotoModel m_markedModel;
};
