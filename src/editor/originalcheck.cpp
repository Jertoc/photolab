#include "originalcheck.h"

#include <QFileInfo>

#include "fingerprintcache.h"
#include "importcopy.h"
#include "offlinepreview.h"

QImage resizedPreview(const QImage &image, const QSize &bounds) {
    if (image.width() <= bounds.width() && image.height() <= bounds.height())
        return image;
    return image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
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
