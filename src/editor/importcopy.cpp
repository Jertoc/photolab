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

QString copyImportFile(const QFileInfo &source, const QString &destination,
                       const QSet<QString> &reservedPathKeys, const std::function<bool()> &cancelled,
                       const QString &prefix, FileStamp *published) {
    if (published)
        *published = {};
    if (cancelled() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return {};
    if (source.absolutePath() == destination && prefix.isEmpty())
        return source.filePath();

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
    const QString extension = source.suffix().isEmpty() ? QString{} : "." + source.suffix();
    QString path = folder.filePath(prefix + source.fileName());
    for (quint64 suffix = 2; !cancelled(); ++suffix) {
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
        path = folder.filePath(prefix + source.completeBaseName() + QString(" (%1)").arg(suffix) + extension);
    }
    return {};
}
