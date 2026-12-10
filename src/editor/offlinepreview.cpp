#include "offlinepreview.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QRegularExpression>
#include <QSaveFile>

namespace {
constexpr qint64 maxRecordBytes = 2 * 1024 * 1024;
constexpr qint64 maxCacheBytes = 128 * 1024 * 1024;
constexpr int digestBytes = 32;

QDir cacheDirectory(const QString &catalog) {
    return QDir(catalog + ".previews");
}

bool ownedCache(const QDir &directory) {
    const QFileInfo root(directory.path());
    const QFileInfo marker(directory.filePath(".photolab-cache-v1"));
    return root.isDir() && !root.isSymLink() && marker.isFile() && !marker.isSymLink();
}

bool createCache(const QDir &directory) {
    if (ownedCache(directory))
        return true;
    const QFileInfo root(directory.path());
    // Only a directory created here may receive the ownership marker.
    if (root.exists() || root.isSymLink() || !QDir(root.absolutePath()).mkdir(root.fileName()))
        return false;
    QFile marker(directory.filePath(".photolab-cache-v1"));
    return marker.open(QIODevice::WriteOnly | QIODevice::NewOnly);
}

QString recordPath(const QString &catalog, const QString &id) {
    const auto key = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
    return cacheDirectory(catalog).filePath(QString::fromLatin1(key) + ".preview");
}

bool evictPreview(const QString &path) {
    QFile record(path);
    if (!record.open(QIODevice::ReadOnly))
        return false;
    const QByteArray fingerprint = record.read(digestBytes);
    record.close();
    if (fingerprint.size() != digestBytes)
        return false;

    // Keep the identity at the same path so concurrent readers always see it.
    QSaveFile replacement(path);
    return replacement.open(QIODevice::WriteOnly) &&
           replacement.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
           replacement.write(fingerprint) == digestBytes && replacement.commit();
}
}

OfflinePreview readOfflinePreview(const QString &catalog, const QString &id) {
    if (catalog.isEmpty() || id.isEmpty())
        return {};
    const QString path = recordPath(catalog, id);
    if (!ownedCache(cacheDirectory(catalog)) || QFileInfo(path).isSymLink())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxRecordBytes)
        return {};
    const QByteArray fingerprint = file.read(digestBytes);
    if (file.size() == digestBytes)
        return {fingerprint, {}};
    QImageReader reader(&file, "png");
    const QSize size = reader.size();
    if (fingerprint.size() != digestBytes || !size.isValid() || size.width() > 512 || size.height() > 512)
        return {};
    const QImage image = reader.read();
    return image.isNull() ? OfflinePreview{} : OfflinePreview{fingerprint, image};
}

void saveOfflinePreview(const QString &catalog, const QString &id, const OfflinePreview &preview) {
    if (catalog.isEmpty() || id.isEmpty() || preview.fingerprint.size() != digestBytes || preview.image.isNull())
        return;
    const auto directory = cacheDirectory(catalog);
    const QString path = recordPath(catalog, id);
    if (!createCache(directory) || QFileInfo(path).isSymLink())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return;
    if (file.write(preview.fingerprint) == digestBytes && preview.image.save(&file, "PNG") &&
        file.size() <= maxRecordBytes)
        file.commit();
}

void pruneOfflinePreviews(const QString &catalog) {
    const auto directory = cacheDirectory(catalog);
    if (catalog.isEmpty() || !ownedCache(directory))
        return;
    static const QRegularExpression recordName(QStringLiteral("^[0-9a-f]{64}\\.preview$"));
    const auto entries = directory.entryInfoList(
        {QStringLiteral("*.preview")}, QDir::Files | QDir::NoSymLinks, QDir::Time);
    qint64 retained = 0;
    for (const auto &entry : entries) {
        if (!recordName.match(entry.fileName()).hasMatch() || entry.size() <= digestBytes)
            continue;
        // The budget covers thumbnails. Each known original keeps its digest.
        const qint64 previewBytes = entry.size() - digestBytes;
        if (previewBytes > maxCacheBytes - retained && evictPreview(entry.filePath()))
            continue;
        retained += previewBytes;
    }
}
