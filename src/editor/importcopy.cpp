#include "importcopy.h"

#include "imaging/photo_io.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QTemporaryFile>
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr qsizetype chunkSize = 256 * 1024;
}

QString importPathKey(const QString &path) {
    // Reserve aliases on case-insensitive and Unicode-normalizing storage, even when offline.
    return path.toCaseFolded().normalized(QString::NormalizationForm_D);
}

bool sameFileVersion(const QFileInfo &before, const QFileInfo &after) {
    return after.isFile() && before.size() == after.size() &&
           before.lastModified() == after.lastModified() &&
           before.fileTime(QFileDevice::FileMetadataChangeTime) ==
               after.fileTime(QFileDevice::FileMetadataChangeTime);
}

QByteArray hashImportFile(QIODevice &file, const std::function<bool()> &cancelled) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(chunkSize, Qt::Uninitialized);
    while (!cancelled()) {
        const auto count = file.read(buffer.data(), buffer.size());
        if (count < 0)
            break;
        if (count == 0)
            return hash.result();
        hash.addData(QByteArrayView(buffer.constData(), count));
    }
    return {};
}

namespace {
// Copies source to a hidden stage in folder, verifies the copy's bytes against the source's, and
// publishes it, without replacing anything, under the first name candidate(attempt) gives (attempts
// from 1) whose importPathKey isn't reserved and no file holds. An empty candidate ends the attempts.
// The stage is removed on cancel or failure, so no partial file is left.
QString stageAndPublish(const QFileInfo &source, const QString &destination, const QSet<QString> &reservedPathKeys,
                        const std::function<bool()> &cancelled, FileStamp *published,
                        const std::function<QString(quint64)> &candidate) {
    QFile original(source.filePath());
    if (!original.open(QIODevice::ReadOnly) || original.size() != source.size())
        return {};
    const QDir folder(destination);
    QTemporaryFile staged(folder.filePath(".photolab-import-XXXXXX"));
    // Copies get the permissions a new file normally gets, not the temporary file's owner-only mode.
    if (!staged.open() || ::fchmod(staged.handle(), newFileMode()) != 0)
        return {};

    QCryptographicHash sourceHash(QCryptographicHash::Sha256);
    QByteArray buffer(chunkSize, Qt::Uninitialized);
    while (!cancelled()) {
        const auto count = original.read(buffer.data(), buffer.size());
        if (count < 0)
            return {};
        if (count == 0)
            break;
        if (staged.write(buffer.constData(), count) != count)
            return {};
        sourceHash.addData(QByteArrayView(buffer.constData(), count));
    }
    if (cancelled() || staged.size() != source.size() || !staged.flush() ||
        !staged.seek(0) || hashImportFile(staged, cancelled) != sourceHash.result() ||
        ::fsync(staged.handle()) != 0)
        return {};
    // The stamp of the descriptor whose bytes were just verified against the source.
    const FileStamp stagedStamp = fileStamp(staged.handle());

    const QByteArray stagedPath = QFile::encodeName(staged.fileName());
    for (quint64 attempt = 1; !cancelled(); ++attempt) {
        const QString path = candidate(attempt);
        if (path.isEmpty())
            return {};
        if (!sameFileVersion(source, QFileInfo(source.filePath())))
            return {};
        // Missing originals still occupy their catalog paths.
        if (!reservedPathKeys.contains(importPathKey(path))) {
            const QByteArray target = QFile::encodeName(path);
            // Publish atomically without overwriting another file, even on a name race.
            int error = 0;
            if (publishWithoutReplacing(stagedPath, target, &error)) {
                staged.setAutoRemove(false);
                // A rename or link keeps the verified inode. A copy fallback makes a new one,
                // which is left for its first load to hash.
                if (published && fileStamp(path) == stagedStamp)
                    *published = stagedStamp;
                return path;
            }
            if (error != EEXIST)
                return {};
        }
    }
    return {};
}
} // namespace

QString copyImportFile(const QFileInfo &source, const QString &destination,
                       const QSet<QString> &reservedPathKeys, const std::function<bool()> &cancelled,
                       const QString &prefix, FileStamp *published) {
    if (published)
        *published = {};
    if (cancelled() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return {};
    if (source.absolutePath() == destination && prefix.isEmpty())
        return source.filePath();
    const QDir folder(destination);
    const QString extension = source.suffix().isEmpty() ? QString{} : "." + source.suffix();
    return stageAndPublish(source, destination, reservedPathKeys, cancelled, published, [&](quint64 attempt) {
        return attempt == 1 ? folder.filePath(prefix + source.fileName())
                            : folder.filePath(prefix + source.completeBaseName() +
                                              QString(" (%1)").arg(attempt) + extension);
    });
}

QString copyImportFileTo(const QFileInfo &source, const QString &planned, const QSet<QString> &reservedPathKeys,
                         const std::function<bool()> &cancelled, const std::function<QString()> &replan,
                         FileStamp *published) {
    if (published)
        *published = {};
    if (planned.isEmpty() || cancelled() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return {};
    // A date folder is made when its first copy is; folders made for a copy that then fails or is
    // cancelled are removed again when they are still empty.
    const QString folder = QFileInfo(planned).absolutePath();
    QStringList made;
    for (QString missing = folder; !QFileInfo(missing).exists() && !QDir(missing).isRoot();
         missing = QFileInfo(missing).absolutePath())
        made.prepend(missing);
    if (!made.isEmpty() && !QDir().mkpath(folder))
        return {};
    const QString copied = stageAndPublish(source, folder, reservedPathKeys, cancelled, published,
                                           [&](quint64 attempt) {
        if (attempt == 1)
            return planned;
        if (attempt > 100)
            return QString{};
        // The planned name was taken meanwhile: the next free one, in the same folder.
        const QString next = replan();
        return QFileInfo(next).absolutePath() == folder ? next : QString{};
    });
    if (copied.isEmpty()) {
        for (auto it = made.crbegin(); it != made.crend(); ++it)
            QDir().rmdir(*it);
    }
    return copied;
}
