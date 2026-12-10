#pragma once

// Photo metadata (EXIF, IPTC, and XMP) through Exiv2. Only Qt types appear
// here: Exiv2 is linked privately, so no Exiv2 header reaches dependents.

#include <QString>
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
