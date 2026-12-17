#pragma once

#include "imaging/adjustments.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <optional>
#include <memory>

class QLockFile;

struct Culling {
    int rating = 0;
    int flag = 0;
    int label = 0;
};

// A photo's editable metadata, stored in the catalog apart from the file's own (schema v7).
struct PhotoMetadata {
    QString title, caption, creator, copyright;
    // A capture time the user set, replacing the file's: ISO 8601 local time
    // ("2024-06-15T14:30:45", optional fractional seconds) with an optional
    // "Z" or "+hh:mm" offset. Empty when unset.
    QString captureOverride;
    // Keyword paths (issue #236): a keyword's name after its parents', root first, joined with "|"
    // as Lightroom's lr:hierarchicalSubject is ("Places|Canada|Edmonton"); a top-level keyword's path
    // is its name, as every keyword's was before the tree. Unique by their case-folded Unicode NFC
    // form ("Ärger" and "ärger" are one keyword; "ß" and "ss" are two). Saving trims them, normalizes
    // them to NFC, and drops repeats, keeping the first spelling; loading returns them ordered by
    // that folded form.
    QStringList keywords;
    // The sidecar as Photo Lab last read or wrote it: lowercase hex SHA-256, size in bytes,
    // and modification time in nanoseconds. Empty or unset when there is none.
    QString sidecarSha256;
    std::optional<qint64> sidecarSize, sidecarMtimeNs;

    bool operator==(const PhotoMetadata &other) const {
        return title == other.title && caption == other.caption && creator == other.creator &&
               copyright == other.copyright && captureOverride == other.captureOverride &&
               keywords == other.keywords && sidecarSha256 == other.sidecarSha256 &&
               sidecarSize == other.sidecarSize && sidecarMtimeNs == other.sidecarMtimeNs;
    }
    bool operator!=(const PhotoMetadata &other) const { return !(*this == other); }
};

// The read-only metadata cached from a photo file, so offline photos still show it. The
// fields mirror the metadata library's SourceMetadata; the catalog doesn't depend on it.
// Numbers and offsets must lie within metadata/limits.h, the bounds the reader applies.
struct SourceMetadataRecord {
    bool readOk = false;
    // Local wall-clock time, "2024-06-15T14:30:45" with optional fractional seconds. Empty when unknown.
    QString capturedAt;
    // Unset when the file doesn't state it; never guessed.
    std::optional<int> utcOffsetMinutes;
    QString make, model, lens;
    std::optional<double> focalLengthMm, fNumber, exposureSeconds;
    std::optional<int> iso;
    // Decimal degrees, set only as a pair.
    std::optional<double> gpsLatitude, gpsLongitude;
    // EXIF's 35 mm equivalent focal length (catalog version 10); unknown for a row cached before.
    std::optional<int> focalLength35mm;

    bool operator==(const SourceMetadataRecord &other) const {
        return readOk == other.readOk && capturedAt == other.capturedAt &&
               utcOffsetMinutes == other.utcOffsetMinutes && make == other.make && model == other.model &&
               lens == other.lens && focalLengthMm == other.focalLengthMm && fNumber == other.fNumber &&
               exposureSeconds == other.exposureSeconds && iso == other.iso &&
               focalLength35mm == other.focalLength35mm &&
               gpsLatitude == other.gpsLatitude && gpsLongitude == other.gpsLongitude;
    }
    bool operator!=(const SourceMetadataRecord &other) const { return !(*this == other); }
};

// A photo's undo history (issue #16): its steps, oldest first, and the current one, whose edits are
// the photo's. At most maximumSteps are kept.
struct CatalogHistory {
    static constexpr int maximumSteps = 100;
    QList<Adjustments> steps;
    int step = 0;
    bool operator==(const CatalogHistory &other) const { return steps == other.steps && step == other.step; }
};

// Whether a snapshot can have this name once trimmed: not blank, at most
// CatalogSnapshot::maximumNameLength characters, without control characters.
bool isValidSnapshotName(const QString &name);

// A named, saved state of a photo's edits (issue #16).
struct CatalogSnapshot {
    static constexpr int maximumNameLength = 64;
    QString id;
    QString name;
    Adjustments edits;
    // ISO 8601 UTC, as written.
    QString createdAt;
    bool operator==(const CatalogSnapshot &other) const {
        return id == other.id && name == other.name && edits == other.edits && createdAt == other.createdAt;
    }
};

struct CatalogPhoto {
    QString id;
    QString path;
    QSize size;
    Adjustments edits;
    QString folder;
    Culling culling{};
    // On save, nullopt leaves the photo's stored metadata rows untouched, so saving edits or
    // culling can't wipe them; a value replaces them, keywords included. On load, set when
    // the catalog has rows for the photo.
    std::optional<PhotoMetadata> metadata = std::nullopt;
    std::optional<SourceMetadataRecord> source = std::nullopt;
    // Whether its original decodes with a PNG's eXIf orientation applied (see readPhoto). Set for
    // photos imported since Photo Lab applies it; stored in the recipe.
    bool pngExifOrientation = false;
    // On save, nullopt leaves the stored history or snapshots untouched and a value replaces them; the
    // history's current step must be the photo's edits. On load, history is set when the stored steps
    // are whole and agree with the edits (otherwise the edits alone are the history), and snapshots
    // always, in order.
    std::optional<CatalogHistory> history = std::nullopt;
    std::optional<QList<CatalogSnapshot>> snapshots = std::nullopt;
    // A virtual copy (issue #16): the id of the original whose file it shares, and its version name
    // ("Copy 1"); both empty for an original. Set when the copy is first saved; a copy of a copy names
    // the original.
    QString copyOf = {};
    QString versionName = {};
    // On load, set when the photo's edits, a history step, or a snapshot held masks from a newer Photo
    // Lab (an unknown version or component, issue #22), which render as none and are kept in
    // Adjustments::unknownMasks to be written back unchanged. Not saved.
    bool masksUnknown = false;
    // Likewise for heal and clone spots from a newer Photo Lab (issue #24), kept in
    // Adjustments::unknownRetouch. Not saved.
    bool retouchUnknown = false;
    // On save, removes this photo, with everything keyed to it, instead of writing it; any other change
    // to it in the same save is dropped. Removing an original removes its virtual copies with it
    // (issue #232). Never touches a file.
    bool remove = false;
    // On save, a photo the catalog doesn't hold yet goes just before the photo with this id in library
    // order rather than at the end, as an undone remove puts it back where it was (issue #232). Ignored
    // when empty, when that photo isn't there, and for a photo already saved.
    QString placeBefore = {};
};

// Whether a virtual copy can have this version name once trimmed: 1 to 64 characters, no control
// characters.
bool isValidVersionName(const QString &name);

inline const QString QuickCollectionId = QStringLiteral("quick-collection");

// A keyword as shown and stored: trimmed, in Unicode NFC.
QString keywordName(const QString &keyword);
// What makes two keywords the same (the catalog's name_key): the NFC name, case-folded and
// normalized again. "Ärger" and "ärger" match; "ß" and "ss" don't.
QString keywordKey(const QString &keyword);
// Whether the catalog stores keyword: not blank after trimming, at most 256 characters, and
// without control characters.
bool isValidKeyword(const QString &keyword);

// Keyword paths (issue #236). The separator between a keyword and its parent's path.
inline constexpr QChar KeywordPathSeparator = QLatin1Char('|');
// Marks, in memory, a top-level keyword stored before the tree whose name holds the separator, so
// "a|b" kept as one name stays apart from the path "a|b". No keyword name holds a control character.
inline constexpr QChar KeywordLiteralMark = QChar(0x1F);
// The names a keyword path holds, root first, each as keywordName gives it. A marked name, or a path
// with an empty part ("a||b", "|a"), is one name, as such a keyword was stored before the tree.
QStringList keywordPathParts(const QString &path);
// The path the parts make: each part trimmed and joined with the separator. A lone part holding the
// separator is marked as one name.
QString keywordPath(const QStringList &parts);
// path as typed ("Places | Canada"), with each part trimmed ("Places|Canada").
QString keywordPathText(const QString &path);
// The keyword's own name: its path's last part.
QString keywordLeaf(const QString &path);
// The path of its parent, empty at the top level.
QString keywordParent(const QString &path);
// Whether a photo or rule may hold path: a valid keyword, or parts that each are.
bool isValidKeywordPath(const QString &path);
// Whether a keyword in the tree can have this name: a valid keyword without the separator.
bool isValidKeywordNodeName(const QString &name);
// Every key a filter matches keyword by (issue #236): each run of consecutive parts of its path, as
// keywordKey forms, so a filter on a parent ("France", or "Places|France") matches its children at
// any depth, and a top-level keyword matches only itself, as before the tree.
QSet<QString> keywordMatchKeys(const QString &keyword);
// Whether a photo tagged with keyword matches a filter on filterKeyword (see keywordMatchKeys).
bool keywordMatches(const QString &keyword, const QString &filterKeyword);

// A keyword in the tree (issue #236): its path, and the synonyms an export adds with it. Every
// stored keyword is one, top-level keywords included.
struct CatalogKeyword {
    QString path;
    QStringList synonyms;
    bool operator==(const CatalogKeyword &other) const {
        return path == other.path && synonyms == other.synonyms;
    }
};

// A named handful of keywords to add to photos at once (issue #236).
struct CatalogKeywordSet {
    static constexpr int maximumNameLength = 64;
    QString id;
    QString name;
    // Keyword paths, in order.
    QStringList keywords;
    bool operator==(const CatalogKeywordSet &other) const {
        return id == other.id && name == other.name && keywords == other.keywords;
    }
};

// A change to the keyword tree, applied in a save before its photos (issue #236), so photos keep
// their keywords: they are linked to the keyword, not its name.
struct CatalogKeywordChange {
    enum Kind {
        // Adds the keyword at path with any missing parents.
        Create,
        // Gives the keyword at path the name in value.
        Rename,
        // Moves the keyword at path, with its children, under the keyword at value (created when
        // missing), or to the top level when value is empty.
        Move,
        // Replaces the synonyms of the keyword at path.
        SetSynonyms
    };
    Kind kind = Create;
    QString path;
    QString value;
    QStringList synonyms;
};

struct LibraryFilter {
    enum Order { LibraryOrder, NewestFirst, NameAscending, RatingDescending };

    QString search;
    int minimumRating = 0;
    int flag = 2;
    int label = -1;
    int order = LibraryOrder;
    // Keywords a photo must all carry, compared by keywordKey; a parent matches its children at any
    // depth (see keywordMatchKeys).
    QStringList keywords;

    bool isValid() const {
        return minimumRating >= 0 && minimumRating <= 5 && flag >= -1 && flag <= 2 &&
               label >= -1 && label <= 5 && order >= LibraryOrder && order <= RatingDescending &&
               std::all_of(keywords.cbegin(), keywords.cend(), isValidKeywordPath);
    }
    // Whether the filter excludes any photo. The order alone is not a condition.
    bool hasConditions() const {
        return !search.trimmed().isEmpty() || minimumRating > 0 || flag != 2 || label != -1 || !keywords.isEmpty();
    }
};

struct CatalogAlbum {
    enum Kind { Manual, Smart, Stack };
    QString id;
    QString name;
    QStringList photoIds;
    Kind kind = Manual;
    LibraryFilter filter{};
};

struct CatalogContents {
    QList<CatalogPhoto> photos;
    QList<CatalogAlbum> albums;
    QString selection;
    QString error;
    std::shared_ptr<QLockFile> lock;
    // Every keyword of the tree, ordered by keywordKey of its path, and the keyword sets in order
    // (issue #236).
    QList<CatalogKeyword> keywordTree = {};
    QList<CatalogKeywordSet> keywordSets = {};
};

struct CatalogRestore {
    CatalogContents catalog;
    QString recoveryPath;
    QString error;
};

// The schema this build reads and writes; older catalogs migrate up to it.
int catalogSchemaVersion();
// An edit recipe as the catalog stores it (compact JSON), and read back with the catalog's checks
// for a photo of size (full resolution, before rotation): every value in range, valid curves and
// sampled colors, and a crop inside the photo. Edit presets use the same encoding (issue #15).
QString catalogRecipe(const Adjustments &edits);
bool readCatalogRecipe(const QString &stored, const QSize &size, Adjustments &edits);
CatalogContents loadCatalog(const QString &path);
// keywordChanges are applied first, in order, then the photos are written; keywordSets, when given,
// replace the stored sets. A top-level keyword no photo, child, synonym, or set uses is removed when
// a save writes metadata or sets, as unused keywords were before the tree (issue #236).
QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection,
                    const std::optional<QList<CatalogAlbum>> &albums = std::nullopt,
                    const QList<CatalogKeywordChange> &keywordChanges = {},
                    const std::optional<QList<CatalogKeywordSet>> &keywordSets = std::nullopt);
// Whether a keyword set can have this name once trimmed: 1 to 64 characters, no control characters.
bool isValidKeywordSetName(const QString &name);
// Whether text is a capture-time override the catalog accepts: ISO 8601 local time naming a
// real date and time, with optional fractional seconds and an optional "Z" or "±hh:mm" offset
// within ±14:00.
bool isValidCaptureOverride(const QString &text);
// Replaces one photo's cached source metadata in its own transaction, for a catalog transfer
// that already holds the catalog (accepting a changed original). The photo must be saved.
QString saveSourceMetadata(const QString &catalog, const QString &id, const SourceMetadataRecord &record);
// Moves every photo of the file at previousPath (an original and its virtual copies) to newPath,
// if the photo id is still there; otherwise says the entry changed.
QString relinkCatalogPhoto(const QString &catalog, const QString &id,
                           const QString &previousPath, const QString &newPath);
// Moves every photo whose path lies inside the folder from (an absolute path without a trailing
// separator) to the same place inside to, setting each one's folder column from its new path, after a
// folder was renamed or moved on disk (issue #232). Refuses, changing nothing, when a cataloged
// original's path would collide. Returns the number of photos moved through moved, when given.
QString moveCatalogFolder(const QString &catalog, const QString &from, const QString &to, int *moved = nullptr);
QString backupCatalog(const QString &path, const QString &destination);
CatalogRestore restoreCatalog(const QString &path, const QString &source, bool currentReadable);
