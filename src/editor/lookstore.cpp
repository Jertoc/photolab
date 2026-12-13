#include "lookstore.h"

#include "boundedcache.h"

#include "imaging/develop.h"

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

namespace {

// The file's bytes, read with the look size limit; nothing when it can't be read or is larger.
std::optional<QByteArray> readLimited(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QByteArray bytes = file.read(maximumCubeBytes + 1);
    if (bytes.size() > maximumCubeBytes)
        return std::nullopt;
    return bytes;
}

QString idFor(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()) + ".cube";
}

// The name a look without a title was added under, kept beside it as "<id>.name".
QString namePath(const QString &store, const QString &id) {
    return QDir(store).filePath(id + ".name");
}

QString addedName(const QString &store, const QString &id) {
    QFile file(namePath(store, id));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.read(4 * maximumLookName)).simplified().left(maximumLookName);
}

StoredLook describe(const CubeLut &lut, const QString &id, const QString &fallbackName) {
    StoredLook stored;
    stored.id = id;
    stored.size = lut.size;
    stored.name = lut.title.simplified();
    if (stored.name.isEmpty())
        stored.name = fallbackName.simplified();
    if (stored.name.isEmpty())
        stored.name = id.left(12);
    stored.name.truncate(maximumLookName);
    return stored;
}

}  // namespace

bool isLookId(const QString &id) {
    static const QRegularExpression pattern("\\A[0-9a-f]{64}\\.cube\\z");
    return pattern.match(id).hasMatch();
}

QString lookStorePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/photolab/looks";
}

LookImport importLook(const QString &source, const QString &store) {
    LookImport result;
    const auto bytes = readLimited(source);
    if (!bytes)
        return result;
    const CubeRead read = readCube(*bytes);
    result.status = read.status;
    if (read.status != CubeStatus::Read)
        return result;
    const QString id = idFor(*bytes);
    // A look without a title keeps the name it was first added under.
    const QString earlier = addedName(store, id);
    result.look = describe(read.lut, id, earlier.isEmpty() ? QFileInfo(source).completeBaseName() : earlier);
    const bool named = !read.lut.title.simplified().isEmpty() || !earlier.isEmpty();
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
    // The file name it was added under, once the look is stored, and only a real one.
    if (!named && !QFileInfo(source).completeBaseName().simplified().isEmpty()) {
        QSaveFile name(namePath(store, id));
        if (name.open(QIODevice::WriteOnly) && name.write(result.look.name.toUtf8()) >= 0)
            name.commit();
    }
    return result;
}

QList<StoredLook> storedLooks(const QString &store) {
    QList<StoredLook> looks;
    const auto names = QDir(store).entryList(QDir::Files, QDir::Name);
    for (const QString &id : names) {
        if (!isLookId(id))
            continue;
        if (const auto look = storedLook(id, store))
            looks << *look;
    }
    std::stable_sort(looks.begin(), looks.end(), [](const StoredLook &a, const StoredLook &b) {
        const int order = QString::localeAwareCompare(a.name, b.name);
        return order != 0 ? order < 0 : a.id < b.id;
    });
    return looks;
}

CubeRead loadLook(const QString &id, const QString &store) {
    if (!isLookId(id))
        return {};
    const auto bytes = readLimited(QDir(store).filePath(id));
    if (!bytes)
        return {};
    // A file changed since it was stored is not the look the photo chose.
    if (idFor(*bytes) != id)
        return {};
    return readCube(*bytes);
}

bool removeLook(const QString &id, const QString &store) {
    if (!isLookId(id))
        return false;
    QFile look(QDir(store).filePath(id));
    if (look.exists() && !look.remove())
        return false;
    // The name only once the look is gone, so a look kept keeps its name.
    QFile::remove(namePath(store, id));
    return true;
}

std::optional<StoredLook> storedLook(const QString &id, const QString &store) {
    const CubeRead read = loadLook(id, store);
    if (read.status != CubeStatus::Read)
        return std::nullopt;
    return describe(read.lut, id, addedName(store, id));
}

namespace {
// Tables read from the store, by path, while the file keeps its size and time; a null table is a
// file that didn't read as its id.
struct CachedLook {
    qint64 size = -1;
    QDateTime modified;
    std::shared_ptr<const CubeLut> lut;
};
QMutex lookMutex;
// A 65-point table holds about 3 MiB; a handful covers a session.
BoundedCache<CachedLook> lookCache(8);

std::optional<std::shared_ptr<const CubeLut>> cachedLook(const QString &path, const QFileInfo &info) {
    QMutexLocker lock(&lookMutex);
    const auto *found = lookCache.find(path);
    if (found && found->size == info.size() && found->modified == info.lastModified())
        return found->lut;
    return std::nullopt;
}
}  // namespace

namespace {
// The innermost DeferLookReads on this thread, if any.
thread_local DeferLookReads *deferLookReads = nullptr;
}

DeferLookReads::DeferLookReads() : m_previous(std::exchange(deferLookReads, this)) {}

DeferLookReads::~DeferLookReads() {
    deferLookReads = m_previous;
}

bool lookReady(const Adjustments::LookChoice &choice, const QString &store) {
    if (choice.isEmpty() || !isLookId(choice.id))
        return true;
    const QString path = QDir(store).filePath(choice.id);
    const QFileInfo info(path);
    return !info.isFile() || cachedLook(path, info).has_value();
}

bool lookFileMissing(const Adjustments::LookChoice &choice, const QString &store) {
    if (choice.isEmpty())
        return false;
    const QString path = QDir(store).filePath(choice.id);
    const QFileInfo info(path);
    if (!isLookId(choice.id) || !info.isFile())
        return true;
    // A file developing found changed in place, while it stays so.
    const auto cached = cachedLook(path, info);
    return cached && !*cached;
}

namespace {
// Developing reads a recipe's look from the store; installed when the store is linked in, which
// every program with a catalog does.
const bool resolverInstalled = [] {
    setLookResolver([](const Adjustments::LookChoice &choice) { return chosenLook(choice).lut; });
    return true;
}();
}  // namespace


ChosenLook chosenLook(const Adjustments::LookChoice &choice, const QString &store) {
    if (choice.isEmpty())
        return {};
    const int amount = std::clamp(choice.amount, Adjustments::LookChoice::MinAmount, Adjustments::LookChoice::MaxAmount);
    const QString path = QDir(store).filePath(choice.id);
    const QFileInfo info(path);
    if (!isLookId(choice.id) || !info.isFile())
        return {nullptr, amount, true};
    if (const auto cached = cachedLook(path, info))
        return {*cached, amount, !*cached};
    if (deferLookReads) {
        deferLookReads->m_skipped = true;
        return {nullptr, amount, false};
    }
    CubeRead read = loadLook(choice.id, store);
    std::shared_ptr<const CubeLut> lut;
    if (read.status == CubeStatus::Read)
        lut = std::make_shared<const CubeLut>(std::move(read.lut));
    QMutexLocker lock(&lookMutex);
    lookCache.insert(path, {info.size(), info.lastModified(), lut});
    return {lut, amount, !lut};
}
