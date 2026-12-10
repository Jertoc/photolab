#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QStringList>

// Camera RAW extensions decoded with LibRaw, lowercase. TIFF-based RAWs must not go to Qt's TIFF reader, which returns the embedded thumbnail.
const QStringList &rawPhotoExtensions();
QImage readPhoto(const QString &path);
// With replace false, the write fails rather than replace an existing file or symlink, even one created during the write.
bool writePhoto(const QImage &image, const QString &path, bool replace = true);
bool sameFile(const QString &first, const QString &second);

// Publishes stagedPath at target without ever replacing an existing file or symlink there.
// Tries an atomic no-replace rename, then a hard link, then an exclusive create and copy, so
// filesystems without RENAME_NOREPLACE or hard links (NFS, sshfs, some FUSE) still work.
// On success the staged name no longer exists. On failure *error holds the errno; EEXIST means
// the target name is taken and the caller may try another name.
bool publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error);

namespace photo_io_detail {
enum class PublishStep { Rename, Link, Copy };
// Starts publication at a fallback step, so tests can cover paths their filesystem doesn't reach.
bool publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error,
                             PublishStep start);
}
