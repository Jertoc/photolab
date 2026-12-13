#include "profilestore.h"

#include "boundedcache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>

#include "imaging/photo_io.h"

namespace {

// The file's bytes, read with the profile size limit; nothing when it can't be read or is larger.
std::optional<QByteArray> readLimited(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QByteArray bytes = file.read(maximumProfileBytes + 1);
    if (bytes.size() > maximumProfileBytes)
        return std::nullopt;
    return bytes;
}

QString idFor(const QByteArray &bytes, ProfileKind kind) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
           + (kind == ProfileKind::Dcp ? ".dcp" : ".icc");
}

// The name a profile without one of its own was added under, kept beside it as "<id>.name".
QString namePath(const QString &store, const QString &id) {
    return QDir(store).filePath(id + ".name");
}

QString addedName(const QString &store, const QString &id) {
    QFile file(namePath(store, id));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.read(4 * maximumCameraProfileName)).simplified().left(maximumCameraProfileName);
}

StoredCameraProfile describe(const ProfileRead &read, const QString &id, const QString &fallbackName) {
    StoredCameraProfile stored;
    stored.id = id;
    stored.kind = read.kind;
    if (read.kind == ProfileKind::Dcp) {
        stored.name = read.camera.name;
        stored.cameraModel = read.camera.cameraModel;
    } else {
        stored.name = read.icc.description();
    }
    stored.name = stored.name.simplified();
    if (stored.name.isEmpty())
        stored.name = fallbackName.simplified();
    if (stored.name.isEmpty())
        stored.name = id.left(12);
    stored.name.truncate(maximumCameraProfileName);
    return stored;
}

}  // namespace

bool isCameraProfileId(const QString &id) {
    static const QRegularExpression pattern("\\A[0-9a-f]{64}\\.(dcp|icc)\\z");
    return pattern.match(id).hasMatch();
}

QString cameraProfileStorePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/photolab/profiles";
}

CameraProfileImport importCameraProfile(const QString &source, const QString &store) {
    CameraProfileImport result;
    const auto bytes = readLimited(source);
    if (!bytes)
        return result;
    const ProfileRead read = readProfile(*bytes);
    result.status = read.status;
    if (read.status != ProfileStatus::Read)
        return result;
    const QString id = idFor(*bytes, read.kind);
    // A profile without a name of its own keeps the one it was first added under.
    const QString earlier = addedName(store, id);
    result.profile = describe(read, id, earlier.isEmpty() ? QFileInfo(source).completeBaseName() : earlier);
    const bool named = !describe(read, id, {}).name.startsWith(id.left(12)) || !earlier.isEmpty();
    if (!QDir().mkpath(store)) {
        result.failedToWrite = true;
        return result;
    }
    const QString path = QDir(store).filePath(id);
    // Already stored, unchanged: nothing to write.
    if (const auto stored = readLimited(path); !stored || *stored != *bytes) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(*bytes) != bytes->size() || !file.commit()) {
            result.failedToWrite = true;
            return result;
        }
    }
    // The file name it was added under, once the profile is stored, and only a real one: a name
    // that can't be kept leaves the profile named by its id, and stored all the same.
    if (!named && !QFileInfo(source).completeBaseName().simplified().isEmpty()) {
        QSaveFile name(namePath(store, id));
        if (name.open(QIODevice::WriteOnly) && name.write(result.profile.name.toUtf8()) >= 0)
            name.commit();
    }
    return result;
}

QList<StoredCameraProfile> storedCameraProfiles(const QString &store) {
    QList<StoredCameraProfile> profiles;
    const auto names = QDir(store).entryList(QDir::Files, QDir::Name);
    for (const QString &id : names) {
        if (!isCameraProfileId(id))
            continue;
        const ProfileRead read = loadCameraProfile(id, store);
        if (read.status == ProfileStatus::Read)
            profiles << describe(read, id, addedName(store, id));
    }
    std::stable_sort(profiles.begin(), profiles.end(), [](const StoredCameraProfile &a, const StoredCameraProfile &b) {
        const int order = QString::localeAwareCompare(a.name, b.name);
        return order != 0 ? order < 0 : a.id < b.id;
    });
    return profiles;
}

bool removeCameraProfile(const QString &id, const QString &store) {
    if (!isCameraProfileId(id))
        return false;
    QFile profile(QDir(store).filePath(id));
    if (profile.exists() && !profile.remove())
        return false;
    // The name only once the profile is gone, so a profile kept keeps its name.
    QFile::remove(namePath(store, id));
    return true;
}

std::optional<StoredCameraProfile> storedCameraProfile(const QString &id, const QString &store) {
    const ProfileRead read = loadCameraProfile(id, store);
    if (read.status != ProfileStatus::Read)
        return std::nullopt;
    return describe(read, id, addedName(store, id));
}

ChosenCameraProfile chosenCameraProfile(const Adjustments::CameraProfileChoice &choice, const QString &store) {
    if (choice.isEmpty())
        return {};
    struct Cached {
        qint64 size = -1;
        QDateTime modified;
        std::shared_ptr<const ProfileRead> profile;
    };
    static QMutex mutex;
    // A profile with large maps holds a few MiB; a handful covers a session's cameras.
    static BoundedCache<Cached> cache(8);
    const QString path = QDir(store).filePath(choice.id);
    QFileInfo info(path);
    if (!isCameraProfileId(choice.id) || !info.isFile())
        return {nullptr, true};
    {
        QMutexLocker lock(&mutex);
        const auto *found = cache.find(path);
        if (found && found->size == info.size() && found->modified == info.lastModified())
            return {found->profile, false};
    }
    auto read = std::make_shared<const ProfileRead>(loadCameraProfile(choice.id, store));
    if (read->status != ProfileStatus::Read)
        return {nullptr, true};
    QMutexLocker lock(&mutex);
    cache.insert(path, {info.size(), info.lastModified(), read});
    return {read, false};
}

namespace {
struct CachedCamera {
    qint64 size = -1;
    QDateTime modified;
    QString camera;
};
QMutex cameraMutex;
// A path and three numbers each: a large library's worth.
BoundedCache<CachedCamera> cameraCache(4096);

// The cached camera for the file as info describes it, if it was read.
std::optional<QString> cameraFromCache(const QString &path, const QFileInfo &info) {
    QMutexLocker lock(&cameraMutex);
    const auto *found = cameraCache.find(path);
    if (found && found->size == info.size() && found->modified == info.lastModified())
        return found->camera;
    return std::nullopt;
}

void keepCamera(const QString &path, const QFileInfo &info, const QString &camera) {
    QMutexLocker lock(&cameraMutex);
    cameraCache.insert(path, {info.size(), info.lastModified(), camera});
}

// Cameras come from readPhoto's own opens too; installed when the store is linked in.
const bool cameraObserverInstalled = [] {
    setRawCameraObserver([](const QString &path, const QFileInfo &before, const QString &camera) {
        if (takesCameraProfile(path) && before.isFile())
            keepCamera(path, before, camera);
    });
    return true;
}();
}  // namespace

QString cachedCameraModel(const QString &path) {
    const QFileInfo info(path);
    if (!takesCameraProfile(path) || !info.isFile())
        return {};
    if (const auto known = cameraFromCache(path, info))
        return *known;
    const QString camera = rawCameraModel(path);
    keepCamera(path, info, camera);
    return camera;
}

std::optional<QString> knownCameraModel(const QString &path) {
    const QFileInfo info(path);
    if (!takesCameraProfile(path) || !info.isFile())
        return QString();
    return cameraFromCache(path, info);
}

bool takesCameraProfile(const QString &path) {
    return rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower());
}

ProfileRead loadCameraProfile(const QString &id, const QString &store) {
    if (!isCameraProfileId(id))
        return {};
    const auto bytes = readLimited(QDir(store).filePath(id));
    if (!bytes)
        return {};
    ProfileRead read = readProfile(*bytes);
    // A file changed since it was stored is not the profile the photo chose.
    if (read.status == ProfileStatus::Read && idFor(*bytes, read.kind) != id)
        return {};
    return read;
}
