#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

// Camera RAW extensions decoded with LibRaw, lowercase. TIFF-based RAWs must not go to Qt's TIFF reader, which returns the embedded thumbnail.
const QStringList &rawPhotoExtensions();
QImage readPhoto(const QString &path);
bool writePhoto(const QImage &image, const QString &path);
bool sameFile(const QString &first, const QString &second);
