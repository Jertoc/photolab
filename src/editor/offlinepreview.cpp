#include "offlinepreview.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QRegularExpression>
#include <QSaveFile>

namespace {
constexpr qint64 maxRecordBytes = 2 * 1024 * 1024;
constexpr qint64 maxCacheBytes = 128 * 1024 * 1024;
constexpr int digestBytes = 32;
constexpr quint32 verifiedMagic = 0x504c5631; // "PLV1"
constexpr qint64 verifiedBytes = 4 + digestBytes + 4 * 8;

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

QString recordPath(const QString &catalog, const QString &id, const char *extension = ".preview") {
    const auto key = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
    return cacheDirectory(catalog).filePath(QString::fromLatin1(key) + QLatin1String(extension));
}

// A `.verified` file names the fingerprint it belongs to, so it is ignored once the record's
// fingerprint changes, whichever of the two files was written last. Older versions ignore it.
FileStamp readVerified(const QString &catalog, const QString &id, const QByteArray &fingerprint) {
    const QString path = recordPath(catalog, id, ".verified");
    if (QFileInfo(path).isSymLink())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() != verifiedBytes)
        return {};
    QDataStream in(&file);
    quint32 magic = 0;
    QByteArray digest(digestBytes, Qt::Uninitialized);
    FileStamp stamp;
    in >> magic;
    in.readRawData(digest.data(), digestBytes);
    in >> stamp.size >> stamp.mtimeNs >> stamp.device >> stamp.inode;
    if (in.status() != QDataStream::Ok || magic != verifiedMagic || digest != fingerprint)
        return {};
    return stamp;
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

OfflinePreview readOfflinePreview(const QString &catalog, const QString &id, bool withImage) {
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
        return {fingerprint, {}, readVerified(catalog, id, fingerprint)};
    QImageReader reader(&file, "png");
    const QSize size = reader.size();
    if (fingerprint.size() != digestBytes || !size.isValid() || size.width() > 512 || size.height() > 512)
        return {};
    // Only the fingerprint and stamp are wanted, as for every original that still matches: the
    // preview's pixels aren't decoded (issue #244).
    if (!withImage)
        return {fingerprint, {}, readVerified(catalog, id, fingerprint), true};
    const QImage image = reader.read();
    return image.isNull() ? OfflinePreview{}
                          : OfflinePreview{fingerprint, image, readVerified(catalog, id, fingerprint), true};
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

bool copyOfflinePreview(const QString &catalog, const QString &from, const QString &to) {
    if (catalog.isEmpty() || from.isEmpty() || to.isEmpty() || !ownedCache(cacheDirectory(catalog)))
        return false;
    const auto copy = [&](const char *extension) {
        const QString source = recordPath(catalog, from, extension);
        const QString target = recordPath(catalog, to, extension);
        QFile input(source);
        if (QFileInfo(source).isSymLink() || QFileInfo(target).isSymLink() || !input.open(QIODevice::ReadOnly) ||
            input.size() > maxRecordBytes)
            return false;
        const QByteArray bytes = input.readAll();
        QSaveFile output(target);
        return output.open(QIODevice::WriteOnly) &&
               output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
               output.write(bytes) == bytes.size() && output.commit();
    };
    // Fingerprints only: the record is copied byte for byte, so its pixels needn't be decoded (issue #244).
    const QByteArray fingerprint = readOfflinePreview(catalog, from, false).fingerprint;
    if (fingerprint.isEmpty() || !copy(".preview"))
        return false;
    copy(".verified"); // Optional: without it, the copy hashes the file once.
    return readOfflinePreview(catalog, to, false).fingerprint == fingerprint;
}

void saveVerifiedStamp(const QString &catalog, const QString &id, const Fingerprint &fingerprint) {
    if (catalog.isEmpty() || id.isEmpty() || fingerprint.digest.size() != digestBytes ||
        !fingerprint.stamp.isValid())
        return;
    const QString path = recordPath(catalog, id, ".verified");
    if (!createCache(cacheDirectory(catalog)) || QFileInfo(path).isSymLink())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return;
    QDataStream out(&file);
    const auto &stamp = fingerprint.stamp;
    out << verifiedMagic;
    out.writeRawData(fingerprint.digest.constData(), digestBytes);
    out << stamp.size << stamp.mtimeNs << stamp.device << stamp.inode;
    if (out.status() == QDataStream::Ok)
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
