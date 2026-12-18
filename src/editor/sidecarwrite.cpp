#include "sidecarwrite.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>

#include <cerrno>
#include <cstring>
#include <optional>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "imaging/photo_io.h"
#include "metadata/limits.h"
#include "metadata/metadata.h"

namespace {
QMutex hookMutex;
std::function<void()> beforeReplaceHook;

void beforeReplace() {
    std::function<void()> hook;
    {
        QMutexLocker lock(&hookMutex);
        hook = beforeReplaceHook;
    }
    if (hook)
        hook();
}

qint64 modifiedNs(const struct stat &status) {
    return qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec;
}

QString errorText(int code) { return QString::fromLocal8Bit(std::strerror(code)); }

// Makes a rename or a new name in folder durable.
void syncFolder(const QString &folder) {
    const int descriptor = ::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor >= 0) {
        ::fsync(descriptor);
        ::close(descriptor);
    }
}

constexpr auto stagePrefix = ".photolab-sidecar-";

// Removes stage files an earlier write left in folder when it crashed or lost power before its
// rename: only regular files named exactly like one, the user's own, and untouched for an hour, so a
// stage another write is still using is left alone unless that write has stalled that long (its
// publish then fails, leaving the sidecar as it was). Each folder is swept once per session, so a
// large folder isn't listed on every write.
void removeStaleStages(const QString &folder) {
    static QMutex sweptMutex;
    static QSet<QString> swept;
    {
        QMutexLocker lock(&sweptMutex);
        if (swept.contains(folder))
            return;
        swept.insert(folder);
    }
    const QDir dir(folder);
    const QString prefix = QString::fromLatin1(stagePrefix);
    const qint64 cutoff = QDateTime::currentSecsSinceEpoch() - 3600;
    static const QRegularExpression stageName(
        QRegularExpression::anchoredPattern(QRegularExpression::escape(prefix) + QStringLiteral("[A-Za-z0-9]{6}")));
    const auto names = dir.entryList({prefix + QStringLiteral("??????")},
                                     QDir::Files | QDir::Hidden | QDir::System | QDir::CaseSensitive);
    for (const auto &name : names) {
        if (!stageName.match(name).hasMatch())
            continue;
        const QByteArray path = QFile::encodeName(dir.filePath(name));
        struct stat entry {};
        if (::lstat(path.constData(), &entry) == 0 && S_ISREG(entry.st_mode) && entry.st_uid == ::geteuid() &&
            entry.st_mtim.tv_sec < cutoff)
            ::unlink(path.constData());
    }
}

SidecarWrite finished(SidecarWrite result, SidecarWrite::Status status, const QString &reason = {}) {
    result.status = status;
    result.reason = reason;
    return result;
}

// The hash of the sidecar now at target, without parsing it, or empty when it can't be read: gone,
// swapped for a symlink or a special file, or past the read limit. read receives its size and
// modification time. The same checks as readSidecar: lstat first, so nothing but a regular file is
// opened, then O_NOFOLLOW | O_NONBLOCK and fstat for a file swapped in between.
QString currentHash(const QString &target, SidecarRead *read = nullptr) {
    if (read)
        *read = SidecarRead{};
    const QByteArray encoded = QFile::encodeName(target);
    struct stat entry {};
    if (::lstat(encoded.constData(), &entry) != 0 || !S_ISREG(entry.st_mode) ||
        entry.st_size > MetadataLimits::maxSidecarBytes)
        return {};
    const int descriptor = ::open(encoded.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0)
        return {};
    struct stat opened {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 total = 0;
    bool ok = ::fstat(descriptor, &opened) == 0 && S_ISREG(opened.st_mode);
    char buffer[65536];
    while (ok) {
        const ssize_t count = ::read(descriptor, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            ok = count == 0;
            break;
        }
        total += count;
        if (total > MetadataLimits::maxSidecarBytes) {
            ok = false;
            break;
        }
        hash.addData(QByteArrayView(buffer, count));
    }
    ::close(descriptor);
    if (!ok)
        return {};
    if (read) {
        read->size = total;
        read->mtimeNs = modifiedNs(opened);
    }
    return QString::fromLatin1(hash.result().toHex());
}
} // namespace

namespace sidecar_write_testing {
void setBeforeReplace(std::function<void()> hook) {
    QMutexLocker lock(&hookMutex);
    beforeReplaceHook = std::move(hook);
}
}

QString sidecarPathFor(const QString &photoPath) {
    const QFileInfo photo(photoPath);
    return photo.absoluteDir().filePath(photo.completeBaseName() + QStringLiteral(".xmp"));
}

SidecarWrite writeSidecarFile(const QString &photoPath, const PhotoMetadata &metadata, const QString &expectedSha256,
                              const QStringList &approvedClears) {
    SidecarWrite result;
    const QString target = sidecarPathFor(photoPath);
    const QString folder = QFileInfo(target).absolutePath();
    result.name = QFileInfo(target).fileName();
    const QByteArray encodedTarget = QFile::encodeName(target);
    if (QFileInfo(photoPath).absoluteFilePath() == target)
        return finished(result, SidecarWrite::Refused, QStringLiteral("original"));

    // What is at the sidecar's name now. lstat doesn't follow a symlink, and nothing that isn't a
    // regular file is opened.
    struct stat entry {};
    const bool exists = ::lstat(encodedTarget.constData(), &entry) == 0;
    if (!exists && errno != ENOENT)
        return finished(result, SidecarWrite::Failed, errorText(errno));
    if (!exists && !approvedClears.isEmpty())
        return finished(result, SidecarWrite::Conflict);
    QByteArray existing;
    QString existingHash;
    mode_t mode = newFileMode();
    std::optional<std::pair<uid_t, gid_t>> ownership;
    if (exists) {
        if (S_ISLNK(entry.st_mode))
            return finished(result, SidecarWrite::Refused, QStringLiteral("symlink"));
        if (!S_ISREG(entry.st_mode))
            return finished(result, SidecarWrite::Refused, QStringLiteral("notRegular"));
        // A hard link to the original: writing would replace a name of the photo itself.
        struct stat original {};
        if (::stat(QFile::encodeName(photoPath).constData(), &original) == 0 && original.st_dev == entry.st_dev &&
            original.st_ino == entry.st_ino)
            return finished(result, SidecarWrite::Refused, QStringLiteral("original"));
        if (entry.st_size > MetadataLimits::maxSidecarBytes)
            return finished(result, SidecarWrite::Refused, QStringLiteral("tooLarge"));
        // A rename replaces a file whatever its mode, so a sidecar the user can't write, for example
        // one locked with mode 0444, is refused here. access() lets root write anything, so the mode
        // bits are checked too: the owner's for the user's own file, and for root, any write bit.
        const bool ownWithoutWriteBit = entry.st_uid == ::geteuid() && !(entry.st_mode & S_IWUSR);
        const bool rootWithoutWriteBits = ::geteuid() == 0 && !(entry.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH));
        if (ownWithoutWriteBit || rootWithoutWriteBits || ::access(encodedTarget.constData(), W_OK) != 0)
            return finished(result, SidecarWrite::Refused, QStringLiteral("readOnlyFile"));
        const SidecarRead read = readSidecar(target, &existing);
        if (read.sha256.isEmpty())
            return finished(result, SidecarWrite::Failed, read.error);
        // A malformed file, or one Photo Lab can't keep safely, is never overwritten, even after a
        // conflict was confirmed.
        if (!read.readOk)
            return finished(result, SidecarWrite::Refused,
                            read.unsafe ? QStringLiteral("cantMergeSafely") : QStringLiteral("malformed"));
        // Compared with the file about to be replaced, not with whichever sidecar was read at import:
        // when only darktable's name existed then, its hash never matches this file.
        if (read.sha256 != expectedSha256) {
            result.sha256 = read.sha256;
            result.size = read.size;
            result.mtimeNs = read.mtimeNs;
            return finished(result, SidecarWrite::Conflict);
        }
        existingHash = read.sha256;
        mode = entry.st_mode & 0777;
        ownership = std::pair(entry.st_uid, entry.st_gid);
    }

    SidecarFields fields;
    fields.title = metadata.title;
    fields.caption = metadata.caption;
    fields.creator = metadata.creator;
    fields.copyright = metadata.copyright;
    fields.capturedAt = metadata.captureOverride;
    // IPTC fields the catalog never read keep the sidecar's own properties (issue #235).
    fields.iptc = metadata.iptc;
    fields.iptcUnread = metadata.iptcUnread;
    // dc:subject holds each keyword's own name, as before the tree; Lightroom's hierarchy gains the
    // paths of keywords that have a parent (issue #236).
    for (const auto &keyword : metadata.keywords) {
        fields.keywords.append(keywordLeaf(keyword));
        if (keywordPathParts(keyword).size() > 1)
            fields.hierarchy.append(keywordPathText(keyword));
    }
    const SidecarMerge merged = mergeSidecar(existing, fields, approvedClears);
    if (!merged.otherLanguages.isEmpty()) {
        result.sha256 = existingHash;
        result.otherLanguages = merged.otherLanguages;
        return finished(result, SidecarWrite::OtherLanguages);
    }
    if (merged.unsafe)
        return finished(result, SidecarWrite::Refused, QStringLiteral("cantMergeSafely"));
    if (!merged.ok)
        return finished(result, exists ? SidecarWrite::Refused : SidecarWrite::Failed,
                        exists ? QStringLiteral("malformed") : merged.error);

    removeStaleStages(folder);
    QTemporaryFile staged(QDir(folder).filePath(QString::fromLatin1(stagePrefix) + QStringLiteral("XXXXXX")));
    if (!staged.open())
        return finished(result, SidecarWrite::Failed, staged.errorString());
    struct stat written {};
    // A rename gives the sidecar the writer's owner and group. Keep the old file's where allowed: the
    // owner only as root, the group when the user belongs to it. Otherwise the writer's stay, as
    // any app's save does.
    if (ownership && ::fchown(staged.handle(), ownership->first, ownership->second) != 0)
        static_cast<void>(::fchown(staged.handle(), uid_t(-1), ownership->second));
    // The replacement keeps the sidecar's permission bits, never setuid, setgid, or sticky; a new
    // sidecar gets the mode a new file normally gets. Set after fchown, which can clear bits.
    // Each step reports its own error, captured before anything else can change errno.
    if (::fchmod(staged.handle(), mode) != 0)
        return finished(result, SidecarWrite::Failed, errorText(errno));
    if (staged.write(merged.bytes) != merged.bytes.size() || !staged.flush())
        return finished(result, SidecarWrite::Failed, staged.errorString());
    if (::fsync(staged.handle()) != 0 || ::fstat(staged.handle(), &written) != 0)
        return finished(result, SidecarWrite::Failed, errorText(errno));
    const QByteArray stagedPath = QFile::encodeName(staged.fileName());
    beforeReplace();

    if (!exists) {
        // A sidecar that appeared meanwhile is never replaced.
        int error = 0;
        if (!publishWithoutReplacing(stagedPath, encodedTarget, &error)) {
            if (error != EEXIST)
                return finished(result, SidecarWrite::Failed, errorText(error));
            SidecarRead found;
            result.sha256 = currentHash(target, &found);
            result.size = found.size;
            result.mtimeNs = found.mtimeNs;
            return finished(result, SidecarWrite::Conflict);
        }
        staged.setAutoRemove(false);
        // A copy fallback makes a new file, so the stamp comes from the published name.
        struct stat published {};
        if (::lstat(encodedTarget.constData(), &published) == 0)
            written = published;
    } else {
        // Compare and swap: replace the sidecar only if it still holds the bytes merged above. A
        // write in the instant between this check and the rename is the one case left undetected.
        SidecarRead found;
        const QString hash = currentHash(target, &found);
        if (hash != existingHash) {
            result.sha256 = hash;
            result.size = found.size;
            result.mtimeNs = found.mtimeNs;
            return finished(result, SidecarWrite::Conflict);
        }
        if (::rename(stagedPath.constData(), encodedTarget.constData()) != 0)
            return finished(result, SidecarWrite::Failed, errorText(errno));
        staged.setAutoRemove(false);
    }
    syncFolder(folder);
    result.sha256 = QString::fromLatin1(QCryptographicHash::hash(merged.bytes, QCryptographicHash::Sha256).toHex());
    result.size = merged.bytes.size();
    result.mtimeNs = modifiedNs(written);
    return finished(result, SidecarWrite::Written);
}
