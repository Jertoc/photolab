#pragma once

// Photo metadata (EXIF, IPTC, and XMP) through Exiv2. Only Qt types appear
// here: Exiv2 is linked privately, so no Exiv2 header reaches dependents.

#include <QString>

// Sets Exiv2 up once per process: the XMP toolkit gets a lock so threads can
// share it, and logging is muted so command-line JSON stays clean. ISO BMFF
// (HEIF, AVIF, CR3) reading needs no setup: Exiv2 0.28 enables it whenever it
// was built with it. Every entry point in this library calls this function;
// calling it again does nothing.
void ensureExiv2Initialized();

// The Exiv2 library version, for example "0.28.3".
QString exiv2Version();
