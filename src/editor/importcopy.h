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
// Copies source to planned, a path a copy import planned (importplan), making its folder when needed.
// The copy is staged in that folder and published only once its bytes match the source, never
// replacing a file; when another file takes planned first, replan gives the next name to try. planned
// itself must not be in reservedPathKeys. On cancel or failure nothing is left: no stage, and no
// folder it made. Returns the path written, or empty.
QString copyImportFileTo(const QFileInfo &source, const QString &planned, const QSet<QString> &reservedPathKeys,
                         const std::function<bool()> &cancelled, const std::function<QString()> &replan,
                         FileStamp *published = nullptr);
