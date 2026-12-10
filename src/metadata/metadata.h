#pragma once

// Photo metadata (EXIF, IPTC, and XMP) through Exiv2. Only Qt types appear
// here: Exiv2 is linked privately, so no Exiv2 header reaches dependents.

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
    // Lowercase hex SHA-256 of the bytes read, their count, and the file's modification time in
    // nanoseconds. Set whenever the bytes were read, even if they didn't parse.
    QString sha256;
    std::optional<qint64> size, mtimeNs;
    // dc:title and dc:rights (the x-default language, else the first), dc:description, and
    // dc:creator joined with "; ". Trimmed, one line except the caption, and cut to the lengths
    // in limits.h without splitting a character.
    QString title, caption, creator, copyright;
    // dc:subject, trimmed and in Unicode NFC, in file order. A keyword that is blank, longer than
    // maxKeywordLength, or holds a control character is dropped. lr:hierarchicalSubject is not read.
    QStringList keywords;
    // The first valid date of exif:DateTimeOriginal, photoshop:DateCreated, and xmp:CreateDate,
    // as SourceMetadata::capturedAt, with its offset only when that date states one.
    QString capturedAt;
    std::optional<int> utcOffsetMinutes;
    // xmp:Rating (-1 to 5), for information: Photo Lab's ratings belong to the catalog.
    std::optional<int> rating;
};

// Reads the XMP sidecar at path. Never throws and is safe on any thread. Refuses a symlink, a file
// that isn't regular, and one larger than maxSidecarBytes, without parsing it. Only reads: the file
// is opened read-only and never written.
SidecarRead readSidecar(const QString &path);
