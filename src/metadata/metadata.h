#pragma once

// Photo metadata (EXIF, IPTC, and XMP) through Exiv2. Only Qt types appear
// here: Exiv2 is linked privately, so no Exiv2 header reaches dependents.

#include "metadata/iptc.h"

#include <QString>
#include <QStringList>
#include <optional>

// Sets Exiv2 up once per process: the XMP toolkit gets a lock so threads can
// share it, and logging is muted so command-line JSON stays clean. ISO BMFF
// (HEIF, AVIF, CR3) reading needs no setup: Exiv2 0.28 enables it whenever it
// was built with it. Every entry point in this library calls this function;
// calling it again does nothing.
void ensureExiv2Initialized();

// The Exiv2 library version, for example "0.28.3".
QString exiv2Version();

// The read-only metadata a photo file carries. A field the file lacks, or
// holds in a malformed form, is empty or unset rather than guessed.
struct SourceMetadata {
    // False when Exiv2 cannot open or parse the file; error then says why.
    bool readOk = false;
    QString error;
    // Local wall-clock capture time, "2024-06-15T14:30:45", with fractional
    // seconds when the file records them ("2024-06-15T14:30:45.042"). Empty
    // when unknown.
    QString capturedAt;
    // The capture time's offset from UTC. Unset when the file doesn't state
    // it; never derived from the reader's time zone.
    std::optional<int> utcOffsetMinutes;
    QString make, model, lens;
    std::optional<double> focalLengthMm, fNumber, exposureSeconds;
    std::optional<int> iso;
    // Decimal degrees, negative for south and west. Set only as a pair.
    std::optional<double> gpsLatitude, gpsLongitude;
    // EXIF's FocalLengthIn35mmFilm: the focal length on a full-frame camera with the same view, which
    // with focalLengthMm gives the camera's crop factor (issue #18).
    std::optional<int> focalLength35mm;
};

// Reads the EXIF and XMP embedded in the file at path. Never throws, and is
// safe to call from several threads at once: each call opens its own image.
SourceMetadata readSourceMetadata(const QString &path);

// An XMP sidecar as read from disk. The hash, size, and modification time describe the exact bytes
// that were parsed, so a later write can tell whether the file changed since.
struct SidecarRead {
    // False when the file couldn't be read or isn't well-formed XMP; error then says why and every
    // field below the stamp is empty.
    bool readOk = false;
    QString error;
    // True when the file is well-formed XMP that Photo Lab can't keep safely: Exiv2 would decode it
    // only in part, or a field Photo Lab manages has a form it can't read and write back exactly,
    // such as a keyword with a qualifier or a language. readOk is then false.
    bool unsafe = false;
    // Lowercase hex SHA-256 of the bytes read, their count, and the file's modification time in
    // nanoseconds. Set whenever the bytes were read, even if they didn't parse.
    QString sha256;
    std::optional<qint64> size, mtimeNs;
    // dc:title and dc:rights (the x-default language, else the first), dc:description, and
    // dc:creator joined with "; ". Trimmed, one line except the caption, and cut to the lengths
    // in limits.h without splitting a character.
    QString title, caption, creator, copyright;
    // The IPTC Core fields (issue #235; see iptc.h), each read as the title is, or as the caption for
    // a multiline one: trimmed, cut to iptc::maxLength, and on one line unless multiline.
    IptcValues iptc;
    // dc:subject, trimmed and in Unicode NFC, in file order. A keyword that is blank, longer than
    // maxKeywordLength, or holds a control character is dropped.
    QStringList keywords;
    // lr:hierarchicalSubject (issue #233): each entry's "|"-separated parts, root first, each trimmed and
    // in Unicode NFC, in file order. An entry is dropped whole when any part is one keywords would drop,
    // or it has more than maxKeywordDepth of them. Kept apart from keywords, which stay what dc:subject
    // holds; SidecarFinder combines the two.
    QStringList hierarchy;
    // The first valid date of exif:DateTimeOriginal, photoshop:DateCreated, and xmp:CreateDate,
    // as SourceMetadata::capturedAt, with its offset only when that date states one.
    QString capturedAt;
    std::optional<int> utcOffsetMinutes;
    // xmp:Rating (-1 to 5; -1 is another app's reject). Unset when missing, out of range, or not a whole
    // number. A new import seeds the catalog's rating from 1 to 5 (issue #233); a sidecar write never
    // changes it.
    std::optional<int> rating;
};

// Reads the XMP sidecar at path. Never throws and is safe on any thread. Refuses a symlink, a file
// that isn't regular, and one larger than maxSidecarBytes, without parsing it. A file that isn't
// laid out as an XMP packet, or that Exiv2 would decode only in part (so a merge would lose some of
// it), reads with readOk false, as malformed XML does. Only reads: the file
// is opened read-only and never written. When bytes is given, it receives exactly the bytes the
// stamp describes (whether or not they parsed), so a writer can merge them; it is empty when the
// file couldn't be read.
SidecarRead readSidecar(const QString &path, QByteArray *bytes = nullptr);

// The fields Photo Lab writes into a sidecar: the catalog's editable metadata for one photo.
struct SidecarFields {
    QString title, caption, creator, copyright;
    // The IPTC Core fields (issue #235). A field whose bit (iptc::bit) is in iptcUnread is left as the
    // file holds it, whatever its value here: the catalog never read or set it, as for a photo cataloged
    // before schema v13, so an empty value doesn't mean the user removed it. Every field is left alone
    // until the caller says otherwise.
    IptcValues iptc;
    quint32 iptcUnread = iptc::allFields;
    // The capture-time override, ISO 8601 with an optional offset; empty leaves the sidecar's
    // dates alone.
    QString capturedAt;
    QStringList keywords;
    // Keyword paths for Lightroom's lr:hierarchicalSubject, "|"-separated, root first
    // ("Places|Canada|Edmonton", issue #236). Each one the file lacks (compared part by part with
    // keywordFold) is added after the file's own entries, which keep their order and spelling.
    QStringList hierarchy;
};

struct SidecarMerge {
    // False on refusal or failure. error then says why.
    bool ok = false;
    QString error;
    // True when the refusal is because the result would lose content, as SidecarRead::unsafe.
    bool unsafe = false;
    // A clear needs confirmation for these distinct translations, e.g. "title: fr".
    QStringList otherLanguages;
    // The new sidecar: an XML declaration and an XMP packet, in a packet wrapper only when the
    // existing file had one, UTF-8.
    QByteArray bytes;
};

// Merges fields into an existing sidecar's bytes in memory, or into an empty one when existing is
// empty, and returns the new file's bytes. Never throws and is safe on any thread; touches no file.
// Keeps unknown namespaces, keywords the catalog would refuse and fields already reading as wanted.
// Changing title, caption, rights or usage terms sets x-default and keeps other languages. Clearing
// removes the entire property, without a marker. Distinct nonblank translations require matching
// approvedClears for this merge only. xmp:MetadataDate is set to now.
// lr:hierarchicalSubject loses the entries of keywords the write removes from dc:subject and gains
// the paths in fields.hierarchy it lacks; otherwise it is left exactly as it was. An entry readSidecar
// skips is never removed.
// Refuses existing bytes that readSidecar would refuse (not well-formed XMP, or XMP that Exiv2 would
// decode only in part), so such a sidecar is never overwritten. The result is checked before it is
// returned: everything outside the managed fields is still there, each managed field holds exactly
// what was intended, and the fields read back as fields.
SidecarMerge mergeSidecar(const QByteArray &existing, const SidecarFields &fields,
                          const QStringList &approvedClears = {});

// The metadata an export embeds in its JPEG or PNG.
struct ExportMetadata {
    QString title, caption, creator, copyright;
    // The IPTC Core fields (issue #235), written as XMP; empty ones are left out. The place names
    // (iptc::FieldInfo::location) are given only when the user asked to include the location.
    IptcValues iptc;
    // dc:subject: with a keyword tree, the keywords, their parents, and their synonyms (issue #236).
    QStringList keywords;
    // lr:hierarchicalSubject, "|"-separated keyword paths; empty writes none (issue #236).
    QStringList hierarchy;
    // The capture time, "YYYY-MM-DDThh:mm:ss" with optional fractional seconds and an optional "Z"
    // or "+hh:mm" offset. Empty writes no date.
    QString capturedAt;
    // The offset when capturedAt states none; unset writes none.
    std::optional<int> utcOffsetMinutes;
    // Decimal degrees. Written only as a pair, and only when the user asked to include the location.
    std::optional<double> gpsLatitude, gpsLongitude;
};

struct EmbedResult {
    // False when Exiv2 couldn't write the metadata or the result didn't read back; error then says why.
    bool ok = false;
    QString error;
    QByteArray bytes;
};

// Embeds metadata into an encoded JPEG, PNG, or TIFF in memory and returns the new file's bytes. Never
// throws and is safe on any thread; touches no file and leaves the image data alone.
// - XMP: dc:title, dc:description, and dc:rights (x-default), dc:creator (split on "; "), dc:subject,
//   lr:hierarchicalSubject when there is a hierarchy, the IPTC Core fields (iptc.h), and the capture
//   time as exif:DateTimeOriginal and photoshop:DateCreated.
// - EXIF: Orientation 1, since an export's pixels are already rotated; DateTimeOriginal with
//   SubSecTimeOriginal and OffsetTimeOriginal; and the GPS position when it is given.
// No IPTC-IIM is written. Empty fields are left out. The result is read again, and must hold the values.
EmbedResult embedMetadata(const QByteArray &encoded, const ExportMetadata &metadata);
// Keep every tag the DNG was written with, its recorded adjustments, and its orientation.
// Whether or not export metadata is embedded, copy the source camera and lens EXIF (Make,
// Model, ISO, LensModel, FNumber, ExposureTime, FocalLength). Use the maker-note lens name
// when LensModel is absent or empty. Read back and verify the values as embedMetadata does.
// The caller checks the sensor data with sameRawDngData.
EmbedResult embedDngMetadata(const QByteArray &dng, const QString &source,
                             const std::optional<ExportMetadata> &metadata);

// The Exif (from its TIFF header) and XMP packet an AVIF or JPEG XL export is encoded with, holding
// exactly what embedMetadata writes; Exiv2 reads those formats but can't write them. ok false, with
// error, when they can't be built.
struct ExportMetadataBlocks {
    bool ok = false;
    QString error;
    QByteArray exif, xmp;
};
ExportMetadataBlocks exportMetadataBlocks(const ExportMetadata &metadata);
// Reads an encoded AVIF or JPEG XL export back and checks it holds exactly metadata, as embedMetadata
// checks what it writes. On success bytes are encoded, unchanged.
EmbedResult checkExportMetadata(const QByteArray &encoded, const ExportMetadata &metadata);

// The rule the catalog compares keywords by (keywordKey in the editor): trimmed, case folded, and in
// Unicode form C. Repeated here because the metadata module doesn't depend on the editor; a test
// keeps the two in step.
QString keywordFold(const QString &keyword);
