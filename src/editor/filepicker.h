// Adapted from Omacut (https://github.com/omacom/omacut), under the MIT license.
#pragma once

#include <QList>
#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void openPhotos() = 0;
    virtual void openImportFolder() = 0;
    virtual void openReplacementPhoto() = 0;
    virtual void openImportDestination() = 0;
    virtual void exportPhoto(const QUrl &suggestedUrl) = 0;
    // A folder to export several photos into.
    virtual void openExportFolder() = 0;
    virtual void saveCatalogBackup(const QUrl &suggestedUrl) = 0;
    virtual void openCatalogBackup() = 0;
    // A new catalog file to create, an existing one to open, and a folder for scheduled backups (issue #243).
    virtual void saveNewCatalog(const QUrl &suggestedUrl) = 0;
    virtual void openExistingCatalog() = 0;
    virtual void openBackupFolder() = 0;
    // A file to export one edit preset to, and one to import (issue #15).
    virtual void saveEditPreset(const QUrl &suggestedUrl) = 0;
    virtual void openEditPreset() = 0;
    // A DNG camera profile or ICC profile to add to the profile store (issue #144).
    virtual void openCameraProfile() = 0;
    // A .cube look to add to the look store (issue #144, slice 4).
    virtual void openLook() = 0;
    // The model file for automatic selections (issue #23).
    virtual void openMaskModel() = 0;
    // A folder to watch for new photos (issue #240).
    virtual void openWatchFolder() = 0;

signals:
    void openSelected(const QList<QUrl> &urls);
    void importFolderSelected(const QUrl &url);
    void replacementPhotoSelected(const QUrl &url);
    void importDestinationSelected(const QUrl &url);
    void exportSelected(const QUrl &url);
    void exportFolderSelected(const QUrl &url);
    void catalogBackupDestinationSelected(const QUrl &url);
    void catalogBackupSourceSelected(const QUrl &url);
    void newCatalogSelected(const QUrl &url);
    void existingCatalogSelected(const QUrl &url);
    void backupFolderSelected(const QUrl &url);
    void editPresetDestinationSelected(const QUrl &url);
    void editPresetSourceSelected(const QUrl &url);
    void cameraProfileSelected(const QUrl &url);
    void lookSelected(const QUrl &url);
    void maskModelSelected(const QUrl &url);
    void watchFolderSelected(const QUrl &url);
    void failed(const QString &message);
};
