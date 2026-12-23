#pragma once

#include "catalog.h"
#include "metadata/limits.h"
#include "metadatapresets.h"
#include "photolibrary.h"
#include "sidecarwrite.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <functional>
#include <optional>

class CatalogSession;

// Reads the file at path with the metadata library into the catalog's form. A file it can't read
// gives a record with readOk false and nothing else. Never throws; safe on any thread.
SourceMetadataRecord readSourceRecord(const QString &path);

// Keywords as the catalog would load them: repeats by keywordKey dropped, keeping the first
// spelling, and the rest ordered by keywordKey in code point order.
QStringList orderedKeywords(const QStringList &keywords);

// Every keyword path of the library's tree and photos, with their parents, by keywordKey, in the spelling
// the catalog keeps.
QHash<QString, QString> knownKeywords(const PhotoLibrary &library);
// path with each part spelled as known already spells it.
QString spelledPath(const QString &path, const QHash<QString, QString> &known);
// A photo's keywords from a sidecar, each once as spelledPath gives it, ordered as orderedKeywords does,
// and added to known for the next ones.
// The nested ones known lacked are added to newPaths, for addToKeywordTree.
QStringList spelledKeywords(const QStringList &keywords, QHash<QString, QString> &known, QStringList *newPaths);
// Adds the paths and their missing parents to the library's keyword tree, keeping it ordered.
void addToKeywordTree(PhotoLibrary &library, const QStringList &paths);

// The selected photo's metadata: the user's editable fields, and the cache of the file's own
// metadata. Edits are trimmed and limited in length, saved through the catalog session's queue as
// soon as they're committed, and kept out of the adjustment undo history.
//
// Nothing is queued while a catalog transfer runs: a read that finishes during one is saved after
// it, and dropped if a restore replaced the library.
//
// The source cache fills in lazily: import reads each new photo, and a photo without a cached
// record (one from a catalog older than v7) is read on a worker the next time its original loads
// and verifies. The result is saved, a failed read included, so a file Exiv2 can't read isn't read
// again on every load; it is read again only when the original's fingerprint changes, which
// OfflineOriginals handles when the user accepts a changed file. A result is dropped when the
// catalog was replaced, the photo's path changed, or the record was filled meanwhile.
class MetadataController : public QObject {
    Q_OBJECT
public:
    // Characters kept after trimming: one line for the title, creator, and copyright, and
    // several for the caption (the IPTC caption limit).
    static constexpr int MaxLineLength = MetadataLimits::maxLineLength;
    static constexpr int MaxCaptionLength = MetadataLimits::maxCaptionLength;

    MetadataController(PhotoLibrary &library, CatalogSession &catalog);

    // The selected photo's editable metadata: photo (the key setField takes), title, caption,
    // creator, copyright, captureOverride, each IPTC field by its key (iptc::fields, issue #235), and
    // keywords (read-only here), and the sidecar's status:
    // sidecar ("read", "unreadable", "none", "written", "conflict", or empty when unknown, as for a
    // photo loaded from the catalog without a recorded sidecar stamp) and sidecarName (empty when
    // not known, as for a photo loaded from the catalog). Empty without a selection.
    QVariantMap metadata() const;
    // The selected photo's cached source metadata, formatted for display: cached, readOk,
    // capturedAt ("2024-06-15 14:30:45"), utcOffset ("+02:00", empty when unknown), camera, lens,
    // focalLength, aperture, shutter, iso, and hasLocation. Coordinates are left out on purpose;
    // sourceLocation gives them only when asked.
    QVariantMap sourceMetadata() const;
    // The selected photo's recorded location: latitude, longitude, and text. Empty when none.
    QVariantMap sourceLocation() const;

    // Commits an editable field (title, caption, creator, copyright, captureOverride, or an IPTC
    // field's key; a changed IPTC field becomes the catalog's to write, see PhotoMetadata) of the
    // photo with photoKey, or of the selected photo when it is empty, so text typed for one photo
    // never lands on the next. Returns an empty string when saved or unchanged; otherwise, changing
    // nothing, "missing" (no such photo), "readOnly" (the catalog can't be written now), or
    // "invalid" (an unknown field, or a capture time that isn't valid ISO 8601).
    QString setField(const QString &field, const QString &value, const QString &photoKey = {});
    // Sets the metadata preset's fields (issue #235) of each photo with one of photoKeys, saving those
    // it changes. Returns how many changed, or -1 when the catalog can't be written now. Not part of the
    // undo history, like any metadata edit.
    int applyPreset(const MetadataPreset &preset, const QStringList &photoKeys);
    // The key metadata() and setField use for photo: its catalog id, or its path without a catalog.
    static QString photoKey(const PhotoLibrary::Photo &photo);

    // The selected photo's keywords, ordered as the catalog loads them. Empty without a selection.
    QStringList keywords() const;
    // Adds keywords to the photo with photoKey, or the selected photo: text may hold several,
    // separated by commas (or Arabic commas), each a name or a path in the keyword tree ("Places|Canada",
    // issue #236). Each is trimmed and normalized to NFC; one the photo already has (by
    // keywordKey, so case and Unicode form don't count) is skipped, and one another photo uses is
    // added in that photo's spelling, as the catalog would store it. Returns an empty string when
    // saved or unchanged; otherwise, adding nothing, "missing", "readOnly", or "invalid" (a keyword
    // longer than 256 characters or holding a control character). Not part of the undo history.
    QString addKeyword(const QString &text, const QString &photoKey = {});
    // Removes the keyword matching text by keywordKey. Returns as addKeyword does; a keyword the
    // photo doesn't have changes nothing.
    QString removeKeyword(const QString &text, const QString &photoKey = {});
    // Up to MaxSuggestions keywords of the library's photos whose keywordKey starts with prefix's,
    // in keywordKey order, leaving out those the selected photo already has.
    QStringList keywordSuggestions(const QString &prefix) const;
    static constexpr int MaxSuggestions = 20;

    // The keyword tree (issue #236): every keyword in the catalog or on a photo, each a map of path,
    // name, parent (its parent's path, empty at the top level), depth (0 at the top level), and
    // synonyms, ordered by keywordKey of the path so each follows its parent. A keyword is named by its
    // path everywhere ("Places|Canada|Edmonton"); the same name can sit under two parents.
    QVariantList keywordTree() const;
    // Each changes the tree, saved through the catalog session's queue; photos keep their keywords, which
    // follow a rename or move. They return an empty string when saved or unchanged; otherwise, changing
    // nothing, "readOnly", "missing" (no keyword at path), "invalid" (a name that is blank, too long,
    // holds a control character or "|", or a move under the keyword itself), or "taken" (its new
    // parent already has a keyword of that name). Not part of the undo history.
    // Adds the keyword at path ("Places|Canada"), with any missing parents.
    QString createKeyword(const QString &path);
    // Gives the keyword at path a new name, keeping its parent.
    QString renameKeyword(const QString &path, const QString &name);
    // Moves the keyword at path, with its children, under parent (a path, created when missing), or to
    // the top level when parent is empty.
    QString moveKeyword(const QString &path, const QString &parent);
    // Replaces the keyword's synonyms with the comma-separated names in text, which an export adds to
    // the keywords it embeds.
    QString setKeywordSynonyms(const QString &path, const QString &text);

    // Keyword sets (issue #236): each a map of id, name, and keywords (paths), in order.
    QVariantList keywordSets() const;
    // Adds a set of the comma-separated keyword paths in keywords, creating any missing keyword.
    // Returns its id; otherwise "readOnly" or "invalid" (a blank or overlong name, or no valid keyword).
    QString createKeywordSet(const QString &name, const QString &keywords);
    // Adds every keyword of the set with id to the photo with photoKey, or the selected photo, as
    // addKeyword does. Returns as addKeyword does, or "missing" for an unknown set.
    QString applyKeywordSet(const QString &id, const QString &photoKey = {});

    // Starts writing the photo's catalog metadata to "<basename>.xmp" beside its original (see
    // writeSidecarFile) on a worker, only on this explicit request, so a slow disk or Exiv2 lock
    // never stalls the window. One write runs at a time, and no restore or backup starts until it
    // is recorded. Returns "started"; sidecarWriteFinished then gives the result. Otherwise, having
    // started nothing: "missing", "readOnly", "busy" (another write is running), or "offline" (the
    // original isn't at its path).
    QString writeSidecar(const QString &photoKey = {});
    // Retry just this write against the bytes and translations named by the prompt.
    QString confirmLanguageClear(const QString &photoKey, const QStringList &languages, const QString &sha256);
    // After a conflict, and the user's second confirmation: writes as writeSidecar does, merging into
    // the sidecar that caused the conflict, but only while it still holds the same bytes; if it
    // changed again that is a new conflict. Without a conflict it is writeSidecar.
    QString overwriteSidecar(const QString &photoKey = {});
    // Replaces the photo's title, caption, creator, copyright, capture-time override, and keywords
    // with its sidecar's, read as import reads it ("<basename>.xmp", else "<name.ext>.xmp"), records
    // that file's stamp, and clears a conflict. Returns an empty string when loaded; otherwise,
    // changing nothing, "missing", "readOnly", "busy" (a sidecar write is running), "none" (no
    // sidecar), or "unreadable".
    QString loadSidecar(const QString &photoKey = {});

    // The original at row loaded and matched its fingerprint; reads its source metadata on a
    // worker when none is cached. One read runs at a time; the latest request waits for it.
    void originalLoaded(int row);
    // Reads, in the background, the source metadata of the photos with these keys that have none yet,
    // so a library filter or the capture-time order that waits for them becomes complete (issue #234,
    // maintainer decision D4). Replaces the earlier waiting list. One read runs at a time on a worker,
    // after any original-load read, and checks the original against its fingerprint first; one that is
    // missing or changed stays unread, and isn't tried again until the catalog is replaced. Each result
    // is applied on the GUI thread and saved through the catalog session's queue, as an original-load
    // read is, so a background read never writes the catalog itself.
    void readMissingSources(const QStringList &keys);
    // How many background reads are waiting, besides any running.
    int queuedReads() const { return int(m_queue.size()); }
    // Whether a sidecar write is running.
    bool writing() const { return m_writing; }
    // Whether a source read is running.
    bool reading() const { return m_reading; }
    // Saves the source records read while a transfer ran, unless a restore replaced the library.
    void transferFinished();

    // The value setField stores for field, or nullopt when it would refuse it.
    static std::optional<QString> cleanedValue(const QString &field, const QString &value);

signals:
    // The selected photo's metadata changed in place: an edit, or a lazily read source arrived.
    void metadataChanged();
    // A write started by writeSidecar or overwriteSidecar finished for the photo with photoKey
    // (photoKey(photo): its ID, or its path when it has none). result is "" when written; otherwise, having written nothing, "conflict"
    // (metadata.sidecar becomes "conflict"), "symlink", "notRegular", "original", "malformed",
    // "otherLanguages" (languages and sha256 identify the proposed clear), "cantMergeSafely",
    // "tooLarge", "readOnlyFile", "failed", or "missing" (the photo left the
    // library meanwhile; the file may have been written, and the next write then sees a conflict).
    void sidecarWriteFinished(const QString &photoKey, const QString &result, const QStringList &languages,
                              const QString &sha256);
    void writingChanged();

private:
    struct Request {
        // PhotoLibrary::photosGeneration: a remove or its undo moves rows but keeps the request.
        int generation = -1;
        QString id;
        QString path;
        // A background read, whose original hasn't been checked against its fingerprint yet.
        bool verify = false;
    };
    // The current row of the request's photo, found by its key, as a remove or its undo moves rows;
    // -1 when it left the library or the library was replaced.
    int rowOf(const Request &request) const;
    void startRead(const Request &request);
    // Starts the waiting original-load read, else the next background read, if any.
    void startNext();
    // The library row of the photo with key, or of the selected photo when it is empty; -1 if none.
    int rowFor(const QString &key) const;
    // Stores the row's new keywords, queues the save, and updates the model and the panel.
    void saveKeywords(int row, const QStringList &keywords);
    // Adds the keyword paths to the row's keywords, as addKeyword describes.
    void addKeywordPaths(int row, const QStringList &paths);
    // Renames every keyword path starting with from (from itself and its children) to start with to,
    // in the tree, on the photos, and in the sets, after a rename or move.
    void replaceKeywordPaths(const QString &from, const QString &to);
    // Drops top-level keywords nothing uses from the library's tree, as a catalog save does.
    void pruneKeywordTree();
    QString write(const QString &photoKey, bool overwrite, const QStringList &approvedClears = {},
                  const QString &confirmedHash = {});
    void setWriting(bool writing);
    // Records a finished write's result for the photo with id, if it is still in the same library.
    QString applyWrite(int generation, const QString &id, const QString &path, const SidecarWrite &result);
    // Queues the row's edited metadata for saving and tells the panel when it is the selection.
    void saveMetadata(int row);

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    bool m_reading = false;
    bool m_writing = false;
    std::optional<Request> m_pending;
    // Background reads waiting, in order, and the photos (by key) already read or tried in the background
    // for the library generation m_triedGeneration, so one that is offline isn't tried in a loop.
    QList<Request> m_queue;
    QSet<QString> m_tried;
    int m_triedGeneration = -1;
    // A finished read is being applied; reads asked for meanwhile start after it.
    bool m_applying = false;
    // Reads that finished during a transfer, saved by transferFinished.
    QList<Request> m_unsaved;
};

namespace metadata_controller_testing {
// Replaces the metadata library in readSourceRecord, so a test can count reads, make one fail, or
// hold a worker. Empty restores it.
void setSourceReader(std::function<SourceMetadataRecord(const QString &path)> reader);
}
