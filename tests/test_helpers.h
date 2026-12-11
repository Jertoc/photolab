#pragma once

// Helpers shared by the test executables.

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "editor/filepicker.h"

class QQuickItem;

namespace photolab_test {

class CatalogTestPicker : public FilePicker {
public:
    void openPhotos() override {}
    void openImportFolder() override {}
    void openReplacementPhoto() override { ++replacementRequests; }
    int replacementRequests = 0;
    void openImportDestination() override { ++destinationRequests; }
    int destinationRequests = 0;
    void exportPhoto(const QUrl &) override { ++exportRequests; }
    int exportRequests = 0;
    void saveCatalogBackup(const QUrl &) override {}
    void openCatalogBackup() override {}
};

bool write(const QString &path, const QByteArray &contents);
int lines(const QString &path);
QQuickItem *item(QQuickItem *from, const QString &name);
QString fakeHyprctl(const QString &directory);
QJsonObject readCatalog(const QString &path);
QStringList placeholders(const QString &text);
QMap<QString, bool> translatables(const QString &folder, QStringList *problems);

} // namespace photolab_test
