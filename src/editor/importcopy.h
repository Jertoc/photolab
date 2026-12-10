#pragma once

#include <QByteArray>
#include <QFileInfo>
#include <QSet>
#include <functional>

class QIODevice;

QString importPathKey(const QString &path);
bool sameFileVersion(const QFileInfo &before, const QFileInfo &after);
QByteArray hashImportFile(QIODevice &file, const std::function<bool()> &cancelled);
QString copyImportFile(const QFileInfo &source, const QString &destination,
                       const QSet<QString> &reservedPathKeys, const std::function<bool()> &cancelled,
                       const QString &prefix = {});
