#include "storedpreview.h"

#include <QFileInfo>

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "profilestore.h"

QImage developPreview(const QImage &decoded, const QSize &size, const Adjustments &edits) {
    if (decoded.isNull())
        return {};
    // Detail is measured in the original's pixels, which the decoded preview has fewer of.
    const double scale = size.width() > 0 ? double(decoded.width()) / size.width() : 1.0;
    return applyEffects(cropPhoto(developBasePhoto(decoded, edits), edits.crop, rotatedSize(size, edits.rotation)),
                        edits, scale);
}

QImage renderStoredPreview(const QString &catalog, const StoredPreviewSource &photo) {
    QFileInfo source(photo.path);
    source.stat();
    // The saved preview's pixels are read only when the original can't be used.
    const auto cached = readOfflinePreview(catalog, photo.id, false);
    // Through the photo's camera profile when it has one in the store; an offline preview, and a
    // missing profile, show the built-in color.
    const ChosenCameraProfile profile =
        takesCameraProfile(photo.path) ? chosenCameraProfile(photo.edits.cameraProfile) : ChosenCameraProfile{};
    const bool matches = sourceMatches(catalog, photo.id, cached, source);
    const PreviewSource read = matches ? readPreviewSource(photo.path, photo.oriented, photo.size, profile.get())
                                       : PreviewSource{};
    const QImage preview = read.fullSize == photo.size && matches && sameFileVersion(source, QFileInfo(photo.path))
                               ? read.image
                               : readOfflinePreview(catalog, photo.id).image;
    return developPreview(preview, photo.size, photo.edits);
}
