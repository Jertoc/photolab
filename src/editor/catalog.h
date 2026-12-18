#pragma once

#include "imaging/adjustments.h"
#include "metadata/iptc.h"

#include <QDate>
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
    // The IPTC Core fields (schema v13, issue #235; see metadata/iptc.h), each cleaned as the editor
    // stores it.
    IptcValues iptc;
    // The IPTC fields (iptc::bit) whose value Photo Lab has never read from a sidecar or been given:
    // every field of a photo cataloged before v13, and of any photo whose sidecar was never read,
    // with or without a photo_metadata row. A sidecar write leaves those properties as the file has
    // them, so neither an upgrade nor another app's sidecar appearing later loses a city or credit
    // the catalog didn't read. Reading the sidecar clears every bit; an edit or a metadata preset
    // clears its fields' bits.
    quint32 iptcUnread = iptc::allFields;

    bool operator==(const PhotoMetadata &other) const {
        return title == other.title && caption == other.caption && creator == other.creator &&
               copyright == other.copyright && captureOverride == other.captureOverride &&
               keywords == other.keywords && sidecarSha256 == other.sidecarSha256 &&
               sidecarSize == other.sidecarSize && sidecarMtimeNs == other.sidecarMtimeNs && iptc == other.iptc &&
               iptcUnread == other.iptcUnread;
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

// The file types a library filter can choose (issue #234), by the original's suffix: "jpeg", "png",
// "tiff", "avif", "raw" (a camera RAW LibRaw decodes, DNG included), and "other".
const QStringList &libraryFileTypes();
// The file type of the original at path, one of libraryFileTypes.
QString libraryFileType(const QString &path);

// An inclusive range of a number; an unset end is open.
template <typename T> struct LibraryRange {
    std::optional<T> minimum, maximum;
    bool isSet() const { return minimum || maximum; }
    bool contains(T value) const { return (!minimum || value >= *minimum) && (!maximum || value <= *maximum); }
    bool operator==(const LibraryRange &other) const { return minimum == other.minimum && maximum == other.maximum; }
    bool operator!=(const LibraryRange &other) const { return !(*this == other); }
};

struct LibraryFilter {
    // CaptureTime and CustomOrder are issue #234's: oldest first by capture time (see
    // libraryCaptureKey), and the view's own order set by dragging.
    enum Order { LibraryOrder, NewestFirst, NameAscending, RatingDescending, CaptureTime, CustomOrder };
    // Whether edited is a condition: any photo, only unedited ones, or only edited ones.
    enum Edited { AnyEdits = -1, Unedited = 0, EditedOnly = 1 };

    QString search;
    int minimumRating = 0;
    int flag = 2;
    int label = -1;
    int order = LibraryOrder;
    // Keywords a photo must all carry, compared by keywordKey; a parent matches its children at any
    // depth (see keywordMatchKeys).
    QStringList keywords;
    // Source metadata conditions (issue #234), each unset or empty when not a condition. The camera
    // (as libraryCameraName gives it) and lens match whole, ignoring case; ranges are inclusive. The
    // capture date is the date of the capture time as the camera's clock stated it (the override,
    // else the file's), never moved to another time zone.
    QString camera;
    QString lens;
    LibraryRange<int> iso;
    LibraryRange<double> focalLength;
    LibraryRange<double> aperture;
    QDate capturedFrom, capturedTo;
    // Any of these types (libraryFileTypes); empty for any.
    QStringList fileTypes;
    int edited = AnyEdits;

    bool isValid() const;
    // Whether the filter excludes any photo. The order alone is not a condition.
    bool hasConditions() const {
        return !search.trimmed().isEmpty() || minimumRating > 0 || flag != 2 || label != -1 || !keywords.isEmpty() ||
               needsSource() || needsCaptureTime() || !fileTypes.isEmpty() || edited != AnyEdits;
    }
    // Whether a condition reads the source metadata cache: camera, lens, ISO, focal length, aperture.
    bool needsSource() const {
        return !camera.isEmpty() || !lens.isEmpty() || iso.isSet() || focalLength.isSet() || aperture.isSet();
    }
    // Whether a condition reads the capture time (the override, else the source's).
    bool needsCaptureTime() const { return capturedFrom.isValid() || capturedTo.isValid(); }
    bool operator==(const LibraryFilter &other) const {
        return search == other.search && minimumRating == other.minimumRating && flag == other.flag &&
               label == other.label && order == other.order && keywords == other.keywords && camera == other.camera &&
               lens == other.lens && iso == other.iso && focalLength == other.focalLength &&
               aperture == other.aperture && capturedFrom == other.capturedFrom && capturedTo == other.capturedTo &&
               fileTypes == other.fileTypes && edited == other.edited;
    }
    bool operator!=(const LibraryFilter &other) const { return !(*this == other); }
};

// What a library filter and the capture-time order read of a photo (issue #234), besides its name,
// culling, and keywords.
struct LibraryPhotoFacts {
    // The cached source metadata; nullopt until the original has been read.
    std::optional<SourceMetadataRecord> source;
    // The user's capture-time override, empty when unset.
    QString captureOverride;
    // Whether its current edits differ from none.
    bool edited = false;
    bool operator==(const LibraryPhotoFacts &other) const {
        return source == other.source && captureOverride == other.captureOverride && edited == other.edited;
    }
    bool operator!=(const LibraryPhotoFacts &other) const { return !(*this == other); }
};

// A photo's camera as the library names it: the model, after the make unless the model already
// starts with it ("Canon EOS R5"; "NIKON CORPORATION NIKON Z 6" stays as the file says). Empty when unknown.
QString libraryCameraName(const SourceMetadataRecord &source);

// Where a photo sorts by capture time (issue #234, maintainer decision D2): first the photos whose
// capture time states its UTC offset, by the true instant; then those whose time has no offset, by
// their wall-clock time; then those with no capture time. The override wins over the file's time, with
// the offset it states (if any). An offset is never guessed: a time without one is never taken as UTC.
struct LibraryCaptureKey {
    enum Group { Instant = 0, LocalTime = 1, None = 2 };
    int group = None;
    // Milliseconds since the epoch: of the instant, or of the wall-clock time read as if it were UTC,
    // which orders local times among themselves only.
    qint64 milliseconds = 0;
    // The capture date as the clock stated it, invalid with no capture time.
    QDate date;
};
LibraryCaptureKey libraryCaptureKey(const LibraryPhotoFacts &facts);

// Whether a photo with these facts matches the filter's metadata, file type, and edited conditions, or
// can't be told yet because its source metadata hasn't been read.
enum class LibraryMatch { Matches, Excluded, NotRead };
LibraryMatch libraryMetadataMatch(const LibraryFilter &filter, const LibraryPhotoFacts &facts, const QString &path);

// How a smart collection's stored rule reads in this build (issue #234, maintainer decision D3).
// Unsupported: it names a rule version or a condition, sort order, or file type this build doesn't
// know, so it is shown with no photos and stored back exactly as it was. Invalid: it is broken,
// which fails the load as it always did.
enum class LibraryRuleRead { Supported, Unsupported, Invalid };
LibraryRuleRead decodeLibraryRule(const QString &stored, LibraryFilter &filter);
// A rule as this build stores it: compact JSON holding each condition only when it is set, so a rule
// without issue #234's conditions is stored as before.
QString encodeLibraryRule(const LibraryFilter &filter);

struct CatalogAlbum {
    enum Kind { Manual, Smart, Stack };
    QString id;
    QString name;
    QStringList photoIds;
    Kind kind = Manual;
    LibraryFilter filter{};
    // A smart collection's rule as stored: written back unchanged while it still reads as filter, so a
    // rule saved by another build keeps its bytes. Empty for a new collection.
    QString rule = {};
    // The stored rule is from a newer build (LibraryRuleRead::Unsupported): filter is empty and never
    // applied, and rule is written back exactly.
    bool ruleUnsupported = false;
};

// The custom orders of the library's photos (issue #234, maintainer decision D1), as photo ids in order.
// All Photos and smart collections show photos in library; a folder shows its own photos in folders,
// so a folder keeps its order when it is renamed or moved. A manual album's order is its photoIds.
// Photos in neither list come after the listed ones, in library order.
struct CatalogOrders {
    QStringList library;
    QStringList folders;
    bool operator==(const CatalogOrders &other) const { return library == other.library && folders == other.folders; }
    bool operator!=(const CatalogOrders &other) const { return !(*this == other); }
};

// A folder Photo Lab imports new photos from while it is open (issue #240, schema v14): by reference,
// or as copies into destination, optionally in date folders and named by a file name template, with the
// edit and metadata presets named (empty for none).
struct CatalogWatchFolder {
    QString id;
    // Absolute; unique in the catalog.
    QString path;
    bool copy = false;
    // For a copy watch only: an absolute folder, and the naming (an export file name template, or
    // empty for the original's name).
    QString destination;
    bool dateFolders = false;
    QString nameTemplate;
    QString editPreset;
    QString metadataPreset;
    bool operator==(const CatalogWatchFolder &other) const {
        return id == other.id && path == other.path && copy == other.copy && destination == other.destination &&
               dateFolders == other.dateFolders && nameTemplate == other.nameTemplate &&
               editPreset == other.editPreset && metadataPreset == other.metadataPreset;
    }
};
// Whether the catalog stores watch: an id, an absolute path, and for a copy watch an absolute
// destination and a valid or empty template; a reference watch has no destination, date folders, or
// template.
bool isValidWatchFolder(const CatalogWatchFolder &watch);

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
    CatalogOrders orders = {};
    // In the order they were added (issue #240).
    QList<CatalogWatchFolder> watchFolders = {};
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
// orders, when given, replace the stored custom orders; ids of photos the catalog doesn't hold after
// this save are left out. watchFolders, when given, replace the stored watch folders (issue #240).
QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection,
                    const std::optional<QList<CatalogAlbum>> &albums = std::nullopt,
                    const QList<CatalogKeywordChange> &keywordChanges = {},
                    const std::optional<QList<CatalogKeywordSet>> &keywordSets = std::nullopt,
                    const std::optional<CatalogOrders> &orders = std::nullopt,
                    const std::optional<QList<CatalogWatchFolder>> &watchFolders = std::nullopt);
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
// Whether the file at path is a backup a restore accepts: a Photo Lab catalog this build reads whose
// copy passes SQLite's integrity check and loads with every record valid. Never writes path. Returns
// why not, or empty. Every backup, manual or scheduled (issue #243), passes it before it is written.
QString validateCatalogBackup(const QString &path);
QString backupCatalog(const QString &path, const QString &destination);
CatalogRestore restoreCatalog(const QString &path, const QString &source, bool currentReadable);
