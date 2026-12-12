#include "storedpreview.h"

#include <QFileInfo>

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "originalcheck.h"

QImage developPreview(const QImage &decoded, const QSize &size, const Adjustments &edits) {
    if (decoded.isNull())
        return {};
    return applyEffects(cropPhoto(developBasePhoto(decoded, edits), edits.crop, rotatedSize(size, edits.rotation)),
                        edits);
}

QImage renderStoredPreview(const QString &catalog, const StoredPreviewSource &photo) {
    QFileInfo source(photo.path);
    source.stat();
    const auto cached = readOfflinePreview(catalog, photo.id);
    const QImage image = readPhoto(photo.path, photo.oriented);
    const bool matches = sourceMatches(catalog, photo.id, cached, source);
    const QImage preview = image.size() == photo.size && matches && sameFileVersion(source, QFileInfo(photo.path))
                               ? resizedPreview(image, previewBounds)
                               : cached.image;
    return developPreview(preview, photo.size, photo.edits);
}
