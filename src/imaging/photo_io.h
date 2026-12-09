#pragma once

#include <QImage>
#include <QString>

QImage readPhoto(const QString &path);
bool writePhoto(const QImage &image, const QString &path);
bool sameFile(const QString &first, const QString &second);
