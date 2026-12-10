#include "importcopy.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QTemporaryFile>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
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
                       const QString &prefix) {
    if (cancelled() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return {};
    if (source.absolutePath() == destination && prefix.isEmpty())
        return source.filePath();

    QFile original(source.filePath());
    if (!original.open(QIODevice::ReadOnly) || original.size() != source.size())
        return {};
    const QDir folder(destination);
    QTemporaryFile staged(folder.filePath(".photolab-import-XXXXXX"));
    if (!staged.open())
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
            if (::renameat2(AT_FDCWD, stagedPath.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0) {
                staged.setAutoRemove(false);
                return path;
            }
            if (errno != EEXIST)
                return {};
        }
        path = folder.filePath(prefix + source.completeBaseName() + QString(" (%1)").arg(suffix) + extension);
    }
    return {};
}
