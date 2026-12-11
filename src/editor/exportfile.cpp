#include "exportfile.h"

#include "imaging/photo_io.h"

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
        return writePhoto(image, path, replace, options.quality, ExportProfile(options.colorProfile))
                   ? ExportResult::Written
                   : ExportResult::WriteFailed;
    // AVIF and JPEG XL are encoded with the metadata, since Exiv2 can't write them, then read back.
    if (encodesMetadata(path)) {
        const ExportMetadataBlocks blocks = exportMetadataBlocks(*metadata);
        if (!blocks.ok)
            return ExportResult::MetadataFailed;
        const QByteArray encoded = encodePhotoBytes(image, path, options.quality, ExportProfile(options.colorProfile),
                                                    {blocks.exif, blocks.xmp});
        if (encoded.isEmpty())
            return ExportResult::WriteFailed;
        if (!checkExportMetadata(encoded, *metadata).ok)
            return ExportResult::MetadataFailed;
        return writePhotoBytes(encoded, path, replace) ? ExportResult::Written : ExportResult::WriteFailed;
    }
    const QByteArray encoded = encodePhotoBytes(image, path, options.quality, ExportProfile(options.colorProfile));
    if (encoded.isEmpty())
        return ExportResult::WriteFailed;
    const EmbedResult embedded = embedMetadata(encoded, *metadata);
    if (!embedded.ok)
        return ExportResult::MetadataFailed;
    return writePhotoBytes(embedded.bytes, path, replace) ? ExportResult::Written : ExportResult::WriteFailed;
}
