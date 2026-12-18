// Adapted from Omacut (https://github.com/omacom/omacut), under the MIT license.
#pragma once

#include <QVariantMap>

#include "editor/filepicker.h"

class QDBusPendingCallWatcher;

class PortalFilePicker : public FilePicker {
    Q_OBJECT

public:
    explicit PortalFilePicker(QObject *parent = nullptr);
    ~PortalFilePicker() override;

    void openPhotos() override;
    void openImportFolder() override;
    void openReplacementPhoto() override;
    void openImportDestination() override;
    void exportPhoto(const QUrl &suggestedUrl) override;
    void openExportFolder() override;
    void saveCatalogBackup(const QUrl &suggestedUrl) override;
    void openCatalogBackup() override;
    void saveNewCatalog(const QUrl &suggestedUrl) override;
    void openExistingCatalog() override;
    void openBackupFolder() override;
    void saveEditPreset(const QUrl &suggestedUrl) override;
    void openCameraProfile() override;
    void openLook() override;
    void openMaskModel() override;
    void openEditPreset() override;
    void openWatchFolder() override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    enum class Action {
        None,
        Open,
        Relink,
        ImportDestination,
        ImportFolder,
        Export,
        ExportFolder,
        CatalogBackup,
        CatalogRestore,
        NewCatalog,
        OpenCatalog,
        BackupFolder,
        EditPresetExport,
        EditPresetImport,
        CameraProfile,
        Look,
        MaskModel,
        WatchFolder
    };

    void requestFolder(const QString &title, Action action);
    void requestFile(const QString &method, const QString &title,
                     QVariantMap options, Action action);
    bool connectToRequestPath(const QString &path);
    void clearPending();
    // Best-effort Close of the pending portal request, if there is one.
    void closePendingRequest();

    QString m_pendingPath;
    Action m_pendingAction = Action::None;
    // Bumped per request, so a late reply for a replaced request is ignored.
    int m_pendingGeneration = 0;
    QDBusPendingCallWatcher *m_pendingWatcher = nullptr;
};
