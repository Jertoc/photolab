#include "fingerprintcache.h"

#include "importcopy.h"
#include "offlinepreview.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <atomic>
#include <ctime>
#include <sys/stat.h>

namespace {
std::atomic<quint64> hashes{0};
// Filesystems such as FAT, exFAT, SMB, and some NFS servers store modification times in coarse
// ticks, so a write in the same tick as a verification can keep the old stamp. As Git does for its
// index, a stamp is trusted only once its modification time is safely in the past.
std::atomic<int> settleSeconds{2};

bool settled(const FileStamp &stamp) {
    const int window = settleSeconds.load();
    if (window == 0)
        return true;
    struct timespec now {};
    ::clock_gettime(CLOCK_REALTIME, &now);
    const qint64 nowNs = qint64(now.tv_sec) * 1000000000 + now.tv_nsec;
    return stamp.mtimeNs <= nowNs - qint64(window) * 1000000000;
}
QMutex memoryMutex;
QHash<QString, Fingerprint> memory;

FileStamp stampOf(const struct stat &status) {
    if (!S_ISREG(status.st_mode))
        return {};
    return {qint64(status.st_size),
            qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec,
            quint64(status.st_dev), quint64(status.st_ino)};
}

QString memoryKey(const QString &catalog, const QString &id) {
    return catalog + QChar(0) + id;
}
}

FileStamp fileStamp(int descriptor) {
    struct stat status;
    return descriptor >= 0 && ::fstat(descriptor, &status) == 0 ? stampOf(status) : FileStamp{};
}

FileStamp fileStamp(const QString &path) {
    struct stat status;
    return ::stat(QFile::encodeName(path).constData(), &status) == 0 ? stampOf(status) : FileStamp{};
}

Fingerprint fingerprintFile(const QFileInfo &info, const std::function<bool()> &cancelled) {
    QFile file(info.filePath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto before = fileStamp(file.handle());
    if (!before.isValid() || before.size != info.size())
        return {};
    ++hashes;
    const auto digest = hashImportFile(file, cancelled);
    // The stamp comes from the descriptor that was read, so it describes exactly the hashed bytes.
    const auto after = fileStamp(file.handle());
    if (digest.isEmpty() || after != before || !sameFileVersion(info, QFileInfo(info.filePath())))
        return {};
    return {digest, after};
}

bool stampSettled(const FileStamp &stamp) {
    return stamp.isValid() && settled(stamp);
}

bool originalMatches(const QString &catalog, const QString &id, const QByteArray &expected,
                     const FileStamp &recorded, const QFileInfo &source) {
    if (expected.isEmpty())
        return true;
    const auto current = fileStamp(source.filePath());
    if (current.isValid() && current.size == source.size()) {
        const auto key = memoryKey(catalog, id);
        QMutexLocker lock(&memoryMutex);
        const auto known = memory.constFind(key);
        if (known != memory.cend() && known->digest == expected && known->stamp == current)
            return true;
        if (recorded == current) {
            memory.insert(key, {expected, current});
            return true;
        }
    }
    const auto fingerprint = fingerprintFile(source, [] { return false; });
    if (fingerprint.digest.isEmpty() || fingerprint.digest != expected)
        return false;
    recordVerifiedOriginal(catalog, id, fingerprint);
    return true;
}

void recordVerifiedOriginal(const QString &catalog, const QString &id, const Fingerprint &fingerprint) {
    if (catalog.isEmpty() || id.isEmpty() || fingerprint.digest.isEmpty() || !fingerprint.stamp.isValid() ||
        !settled(fingerprint.stamp))
        return;
    {
        QMutexLocker lock(&memoryMutex);
        memory.insert(memoryKey(catalog, id), fingerprint);
    }
    saveVerifiedStamp(catalog, id, fingerprint);
}

namespace fingerprint_testing {
quint64 hashCount() {
    return hashes.load();
}

void setSettleSeconds(int seconds) {
    settleSeconds = seconds;
}

void forgetVerified() {
    QMutexLocker lock(&memoryMutex);
    memory.clear();
}
}
