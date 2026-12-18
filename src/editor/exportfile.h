#pragma once

#include "catalog.h"
#include "exportname.h"
#include "imaging/photo_io.h"
#include "imaging/watermark.h"
#include "metadata/metadata.h"

#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QString>
#include <optional>

// What an export embeds and how it is encoded, chosen per export. The desktop asks with the defaults
// below. The command line embeds catalog metadata only when asked. DNGs always try to copy camera EXIF.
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
    // Read, developed, and written at 16 bits (issue #12): PNG, TIFF, and JPEG XL with 16-bit samples,
    // AVIF with 10; JPEG ignores it. Not saved in export presets, which would change their file.
    bool highBitDepth = false;

    bool isValid() const {
        return quality >= minimumQuality && quality <= maximumQuality && longEdge >= 0 &&
               longEdge <= maximumLongEdge && isValidNameTemplate(nameTemplate) && sharpening >= 0 &&
               sharpening <= maximumOutputSharpening && watermark.isValid() && colorProfile >= 0 &&
               colorProfile <= maximumExportProfile;
    }
};

// The keywords an export or sidecar puts in dc:subject for a photo's keyword paths (issue #236): each
// keyword's own name, then its parents and the synonyms of it and its parents (synonyms by keywordKey of
// the path), without repeats by keywordKey. Flat keywords give themselves, as before the tree.
QStringList exportKeywords(const QStringList &paths, const QHash<QString, QStringList> &synonyms = {});
// The paths of keywords that have a parent, for lr:hierarchicalSubject; top-level keywords add none.
QStringList keywordHierarchy(const QStringList &paths);

// The metadata to embed for a photo: its edited title, caption, creator, copyright, and keywords, and
// its capture time (the override, else the file's own). The location only when includeLocation. With a
// keyword tree (issue #236), dc:subject also holds each keyword's parents and synonyms, and
// lr:hierarchicalSubject the paths of keywords that have a parent.
ExportMetadata exportMetadataFor(const PhotoMetadata &edited, const std::optional<SourceMetadataRecord> &source,
                                 bool includeLocation, const QHash<QString, QStringList> &synonyms = {});

// TooLarge: the image is larger than the format holds (AVIF, see fitsExportFormat); nothing is written.
// NotBayerRaw: a DNG export of a photo that isn't a Bayer camera RAW (see rawdng.h). DngWarped: a DNG
// export of a straightened or perspective-corrected photo (issue #17), or one with distortion or fringe
// corrections (issue #18): a DNG's orientation holds the quarter turns and flips, but nothing turns,
// tilts, or undistorts its sensor data. DngMasked: a DNG export of a photo with masks (issue #22),
// whose local adjustments a DNG can't hold.
// ProfileMissing: the camera profile the RAW develops through isn't in the store (issue #144);
// LookMissing: the photo's look isn't in the store (issue #144, slice 4);
// ProfileFailed: the RAW couldn't be developed through it.
// MasksUnknown: the photo has masks from a newer Photo Lab (issue #22), which this build can't apply,
// so it isn't exported without them (maintainer decision, December 14, 2026).
// DngRetouched: a DNG export of a photo with heal or clone spots (issue #24), which a DNG's RAW data
// can't hold. RetouchUnknown: the photo has spots from a newer Photo Lab, which this build can't
// apply, so it isn't exported without them, as for masks. DngBlurred: a DNG export of a photo with lens
// blur (issue #25), which a DNG's RAW data can't hold either.
enum class ExportResult {
    Written, WriteFailed, MetadataFailed, TooLarge, NotBayerRaw, DngWarped, ProfileMissing, ProfileFailed,
    LookMissing, DngMasked, MasksUnknown, DngRetouched, RetouchUnknown, DngBlurred
};

// Whether path names a DNG, which export writes from the original's RAW data (issue #131), not from the
// rendered image.
bool isDngExport(const QString &path);
// Whether a DNG export can honor options: it renders no pixels, so a long edge, sharpening, a
// watermark, and a color profile other than sRGB are refused. The quality is ignored, as a PNG
// ignores it; the metadata choices apply as for every format.
bool dngKeepsOptions(const ExportOptions &options);
// Writes source's RAW data to path as a DNG with edits' rotation and crop (see encodeRawDng), where
// photoSize is the photo's size as read. With or without catalog metadata, copy available Make,
// Model, ISO, LensModel (falling back to the maker-note lens name), FNumber, ExposureTime and
// FocalLength. If Exiv2 cannot read the source, skip that copy and still embed any given metadata.
// MetadataFailed writes nothing if embedding fails or changes sensor data. A source that no longer
// matches sourceBefore also prevents writing. On success *written, when given, is the displayed size.
ExportResult writeRawDngExport(const QString &source, const QString &path, const Adjustments &edits,
                               QSize photoSize, bool replace, const std::optional<ExportMetadata> &metadata,
                               const QFileInfo *sourceBefore = nullptr, QSize *written = nullptr);

// Writes image to path as writePhoto does, scaled to options.longEdge and at options.quality (whose
// isValid the caller has checked; the metadata choices are in metadata). With metadata, the image is
// encoded in memory, the metadata is embedded into those bytes, and they are written with the same
// protections; nothing is written when embedding fails. Without metadata the file is exactly what
// writePhoto writes. On success *written, when given, is the size written.
ExportResult writeExport(const QImage &image, const QString &path, bool replace,
                         const std::optional<ExportMetadata> &metadata, const ExportOptions &options = {},
                         QSize *written = nullptr);
