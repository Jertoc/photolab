#include "exportfile.h"

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "imaging/rawdng.h"
#include "importcopy.h"

#include <QFileInfo>

ExportMetadata exportMetadataFor(const PhotoMetadata &edited, const std::optional<SourceMetadataRecord> &source,
                                 bool includeLocation) {
    ExportMetadata metadata;
    metadata.title = edited.title;
    metadata.caption = edited.caption;
    metadata.creator = edited.creator;
    metadata.copyright = edited.copyright;
    metadata.keywords = edited.keywords;
    if (!edited.captureOverride.isEmpty()) {
        // An override states its own offset, or none.
        metadata.capturedAt = edited.captureOverride;
    } else if (source && source->readOk) {
        metadata.capturedAt = source->capturedAt;
        metadata.utcOffsetMinutes = source->utcOffsetMinutes;
    }
    if (includeLocation && source && source->readOk && source->gpsLatitude && source->gpsLongitude) {
        metadata.gpsLatitude = source->gpsLatitude;
        metadata.gpsLongitude = source->gpsLongitude;
    }
    return metadata;
}

ExportResult writeExport(const QImage &rendered, const QString &path, bool replace,
                         const std::optional<ExportMetadata> &metadata, const ExportOptions &options,
                         QSize *written) {
    if (!options.isValid())
        return ExportResult::WriteFailed;
    // Sharpened at the size written, since resizing softens, then watermarked, so the text itself
    // isn't sharpened. A watermark that can't be drawn writes nothing.
    const QImage image = applyWatermark(
        sharpenForOutput(fitLongEdge(rendered, options.longEdge), OutputSharpening(options.sharpening)),
        options.watermark);
    if (image.isNull())
        return ExportResult::WriteFailed;
    if (!fitsExportFormat(image.size(), path))
        return ExportResult::TooLarge;
    if (written)
        *written = image.size();
    if (!metadata)
        return writePhoto(image, path, replace, options.quality, ExportProfile(options.colorProfile),
                          options.highBitDepth)
                   ? ExportResult::Written
                   : ExportResult::WriteFailed;
    // AVIF and JPEG XL are encoded with the metadata, since Exiv2 can't write them, then read back.
    if (encodesMetadata(path)) {
        const ExportMetadataBlocks blocks = exportMetadataBlocks(*metadata);
        if (!blocks.ok)
            return ExportResult::MetadataFailed;
        const QByteArray encoded = encodePhotoBytes(image, path, options.quality, ExportProfile(options.colorProfile),
                                                    {blocks.exif, blocks.xmp}, options.highBitDepth);
        if (encoded.isEmpty())
            return ExportResult::WriteFailed;
        if (!checkExportMetadata(encoded, *metadata).ok)
            return ExportResult::MetadataFailed;
        return writePhotoBytes(encoded, path, replace) ? ExportResult::Written : ExportResult::WriteFailed;
    }
    const QByteArray encoded =
        encodePhotoBytes(image, path, options.quality, ExportProfile(options.colorProfile), {}, options.highBitDepth);
    if (encoded.isEmpty())
        return ExportResult::WriteFailed;
    const EmbedResult embedded = embedMetadata(encoded, *metadata);
    if (!embedded.ok)
        return ExportResult::MetadataFailed;
    return writePhotoBytes(embedded.bytes, path, replace) ? ExportResult::Written : ExportResult::WriteFailed;
}

bool isDngExport(const QString &path) {
    return QFileInfo(path).suffix().compare("dng", Qt::CaseInsensitive) == 0;
}

bool dngKeepsOptions(const ExportOptions &options) {
    return options.longEdge == 0 && options.sharpening == 0 && options.watermark.text.isEmpty() &&
           options.colorProfile == 0;
}

ExportResult writeRawDngExport(const QString &source, const QString &path, const Adjustments &edits,
                               QSize photoSize, bool replace, const std::optional<ExportMetadata> &metadata,
                               const QFileInfo *sourceBefore, QSize *written) {
    if (edits.hasUnknownMasks())
        return ExportResult::MasksUnknown;
    if (edits.hasUnknownRetouch())
        return ExportResult::RetouchUnknown;
    if (!dngKeepsGeometry(edits))
        return ExportResult::DngWarped;
    if (!edits.masks.empty())
        return ExportResult::DngMasked;
    if (!edits.spots.empty())
        return ExportResult::DngRetouched;
    if (edits.lensBlur.active())
        return ExportResult::DngBlurred;
    RawDngResult result = encodeRawDng(source, edits, photoSize);
    if (result.status == RawDngStatus::NotRaw || result.status == RawDngStatus::NotBayer)
        return ExportResult::NotBayerRaw;
    if (result.status != RawDngStatus::Written)
        return ExportResult::WriteFailed;
    if (sourceBefore && !sameFileVersion(*sourceBefore, QFileInfo(source)))
        return ExportResult::WriteFailed;
    if (metadata) {
        EmbedResult embedded = embedDngMetadata(result.bytes, *metadata);
        if (!embedded.ok || !sameRawDngData(result.bytes, embedded.bytes))
            return ExportResult::MetadataFailed;
        result.bytes = std::move(embedded.bytes);
    }
    if (!writeFileBytes(result.bytes, path, replace))
        return ExportResult::WriteFailed;
    if (written)
        *written = result.size;
    return ExportResult::Written;
}
