#include "exportfile.h"

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "imaging/rawdng.h"
#include "importcopy.h"

#include <QFileInfo>
#include <QSet>

QStringList exportKeywords(const QStringList &paths, const QHash<QString, QStringList> &synonyms) {
    QStringList keywords;
    QSet<QString> keys;
    const auto add = [&](const QString &keyword) {
        if (!keys.contains(keywordKey(keyword))) {
            keys.insert(keywordKey(keyword));
            keywords.append(keywordName(keyword));
        }
    };
    // Each keyword's own name first, in the photo's order, so a photo without a tree exports as before.
    for (const auto &path : paths)
        add(keywordLeaf(path));
    for (const auto &path : paths) {
        QStringList parts = keywordPathParts(path);
        for (qsizetype count = parts.size() - 1; count > 0; --count)
            add(parts[count - 1]);
        // The synonyms of the keyword and of each parent.
        while (!parts.isEmpty()) {
            for (const auto &synonym : synonyms.value(keywordKey(keywordPath(parts))))
                add(synonym);
            parts.removeLast();
        }
    }
    return keywords;
}

QStringList keywordHierarchy(const QStringList &paths) {
    QStringList hierarchy;
    for (const auto &path : paths) {
        if (keywordPathParts(path).size() > 1)
            hierarchy.append(keywordPathText(path));
    }
    return hierarchy;
}

ExportMetadata exportMetadataFor(const PhotoMetadata &edited, const std::optional<SourceMetadataRecord> &source,
                                 bool includeLocation, const QHash<QString, QStringList> &synonyms) {
    ExportMetadata metadata;
    metadata.title = edited.title;
    metadata.caption = edited.caption;
    metadata.creator = edited.creator;
    metadata.copyright = edited.copyright;
    metadata.keywords = exportKeywords(edited.keywords, synonyms);
    metadata.hierarchy = keywordHierarchy(edited.keywords);
    if (!edited.captureOverride.isEmpty()) {
        // An override states its own offset, or none.
        metadata.capturedAt = edited.captureOverride;
    } else if (source && source->readOk) {
        metadata.capturedAt = source->capturedAt;
        metadata.utcOffsetMinutes = source->utcOffsetMinutes;
    }
    // Place names are location (decision 3 on issue #235): they go out only with the coordinates' option.
    metadata.iptc = edited.iptc;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        if (iptc::fields[field].location && !includeLocation)
            metadata.iptc[field].clear();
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
