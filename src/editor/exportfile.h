#pragma once

#include "catalog.h"
#include "exportname.h"
#include "imaging/photo_io.h"
#include "imaging/watermark.h"
#include "metadata/metadata.h"

#include <QImage>
#include <QString>
#include <optional>

// What an export embeds and how it is encoded, chosen per export. The desktop asks with the defaults
// below; the command line embeds nothing unless asked, so its output stays as it was.
struct ExportOptions {
    static constexpr int minimumQuality = 1;
    static constexpr int maximumQuality = 100;
    // JPEG's limit on either side.
    static constexpr int maximumLongEdge = 65535;

    bool includeMetadata = true;
    // The GPS position is personal, so it is added only when asked for, and implies the metadata.
    bool includeLocation = false;
    // The quality of JPEG, AVIF, and JPEG XL (100 lossless in JPEG XL), 1 to 100; PNG and TIFF ignore it.
    int quality = defaultJpegQuality;
    // The longest side in pixels, scaled down to fit (never up); 0 keeps the rendered size.
    int longEdge = 0;
    // How the export's file is named (see exportname.h). It decides the suggested or generated name,
    // never what is written.
    QString nameTemplate = defaultNameTemplate;
    // Output sharpening (OutputSharpening, 0 Off to 3 High), applied after the long edge.
    int sharpening = 0;
    // A text watermark, drawn after the sharpening; none without text.
    Watermark watermark;
    // The color profile written (ExportProfile, 0 sRGB, 1 Display P3, 2 Adobe RGB), converted to last.
    int colorProfile = 0;

    bool isValid() const {
        return quality >= minimumQuality && quality <= maximumQuality && longEdge >= 0 &&
               longEdge <= maximumLongEdge && isValidNameTemplate(nameTemplate) && sharpening >= 0 &&
               sharpening <= maximumOutputSharpening && watermark.isValid() && colorProfile >= 0 &&
               colorProfile <= maximumExportProfile;
    }
};

// The metadata to embed for a photo: its edited title, caption, creator, copyright, and keywords, and
// its capture time (the override, else the file's own). The location only when includeLocation.
ExportMetadata exportMetadataFor(const PhotoMetadata &edited, const std::optional<SourceMetadataRecord> &source,
                                 bool includeLocation);

// TooLarge: the image is larger than the format holds (AVIF, see fitsExportFormat); nothing is written.
enum class ExportResult { Written, WriteFailed, MetadataFailed, TooLarge };

// Writes image to path as writePhoto does, scaled to options.longEdge and at options.quality (whose
// isValid the caller has checked; the metadata choices are in metadata). With metadata, the image is
// encoded in memory, the metadata is embedded into those bytes, and they are written with the same
// protections; nothing is written when embedding fails. Without metadata the file is exactly what
// writePhoto writes. On success *written, when given, is the size written.
ExportResult writeExport(const QImage &image, const QString &path, bool replace,
                         const std::optional<ExportMetadata> &metadata, const ExportOptions &options = {},
                         QSize *written = nullptr);
