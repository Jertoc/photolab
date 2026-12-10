#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

// Camera RAW extensions decoded with LibRaw, lowercase. TIFF-based RAWs must not go to Qt's TIFF reader, which returns the embedded thumbnail.
const QStringList &rawPhotoExtensions();
QImage readPhoto(const QString &path);
// With replace false, the write fails rather than replace an existing file or symlink, even one created during the write.
bool writePhoto(const QImage &image, const QString &path, bool replace = true);
bool sameFile(const QString &first, const QString &second);
