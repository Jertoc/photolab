#pragma once

#include <QByteArray>
#include <QFileInfo>
#include <QSet>
#include <functional>

#include "fingerprintcache.h"

class QIODevice;

QString importPathKey(const QString &path);
bool sameFileVersion(const QFileInfo &before, const QFileInfo &after);
QByteArray hashImportFile(QIODevice &file, const std::function<bool()> &cancelled);
// When published is given, it receives the copy's stamp if the copy is the verified file itself.
QString copyImportFile(const QFileInfo &source, const QString &destination,
                       const QSet<QString> &reservedPathKeys, const std::function<bool()> &cancelled,
                       const QString &prefix = {}, FileStamp *published = nullptr);
