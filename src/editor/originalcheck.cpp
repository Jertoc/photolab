#include "originalcheck.h"

#include <QFileInfo>
#include <QImageReader>
#include <algorithm>
#include <cmath>

#include "fingerprintcache.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"

QImage resizedPreview(const QImage &image, const QSize &bounds) {
    if (image.width() <= bounds.width() && image.height() <= bounds.height())
        return image;
    return image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

PreviewSource readPreviewSource(const QString &path, bool oriented, const QSize &known, const ProfileRead *profile) {
    if (rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower())) {
        const QImage image = readPhoto(path, oriented, false, ExportProfile::SRgb, profile);
        return {resizedPreview(image, previewBounds), image.size()};
    }
    // Not cataloged yet (an import): the stored size, as only its sides' ratio matters below, so the
    // photo is decoded at the scale it will be opened at.
    const QSize expected = known.isValid() ? known : QImageReader(path).size();
    // The shorter side that keeps the longer one at previewBounds or more, so the fit only scales down.
    const int longer = std::max(expected.width(), expected.height());
    const int shorter = std::min(expected.width(), expected.height());
    const int bound = std::max(previewBounds.width(), previewBounds.height());
    const int minimumSide = expected.isValid() && longer > bound
                                ? int(std::ceil(double(bound) * shorter / longer))
                                : std::max(shorter, bound);
    const ReducedPhoto read = readReducedPhoto(path, std::max(1, minimumSide), oriented);
    return {resizedPreview(read.image, previewBounds), read.fullSize};
}

void saveVerifiedOriginal(const QString &catalog, const QString &id, const Fingerprint &fingerprint,
                          const QImage &image) {
    saveOfflinePreview(catalog, id, {fingerprint.digest, resizedPreview(image, QSize(512, 512))});
    recordVerifiedOriginal(catalog, id, fingerprint);
}

void cacheOriginal(const QString &catalog, const QString &id, const QFileInfo &source, const QImage &image) {
    if (catalog.isEmpty() || id.isEmpty() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return;
    const auto fingerprint = fingerprintFile(source, [] { return false; });
    if (!fingerprint.digest.isEmpty())
        saveVerifiedOriginal(catalog, id, fingerprint, image);
}

bool sourceMatches(const QString &catalog, const QString &id, const OfflinePreview &cached,
                   const QFileInfo &source) {
    return originalMatches(catalog, id, cached.fingerprint, cached.verified, source);
}
