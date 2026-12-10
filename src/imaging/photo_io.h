#pragma once

#include <QImage>
#include <QString>

QImage readPhoto(const QString &path);
// With replace false, the write fails rather than replace an existing file or symlink, even one created during the write.
bool writePhoto(const QImage &image, const QString &path, bool replace = true);
bool sameFile(const QString &first, const QString &second);
