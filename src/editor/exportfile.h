#pragma once

#include "catalog.h"
#include "metadata/metadata.h"

#include <QImage>
#include <QString>
#include <optional>

// What an export embeds, chosen per export. The desktop asks with both defaults below; the command
// line embeds nothing unless asked, so its output stays as it was.
struct ExportOptions {
    bool includeMetadata = true;
    // The GPS position is personal, so it is added only when asked for, and implies the metadata.
    bool includeLocation = false;
};

// The metadata to embed for a photo: its edited title, caption, creator, copyright, and keywords, and
// its capture time (the override, else the file's own). The location only when includeLocation.
ExportMetadata exportMetadataFor(const PhotoMetadata &edited, const std::optional<SourceMetadataRecord> &source,
                                 bool includeLocation);

enum class ExportResult { Written, WriteFailed, MetadataFailed };

// Writes image to path as writePhoto does. With metadata, the image is encoded in memory, the
// metadata is embedded into those bytes, and they are written with the same protections; nothing is
// written when embedding fails. Without metadata the file is exactly what writePhoto writes.
ExportResult writeExport(const QImage &image, const QString &path, bool replace,
                         const std::optional<ExportMetadata> &metadata);
