#pragma once

#include "catalog.h"
#include "catalogsession.h"
#include "collections.h"
#include "photolibrary.h"
#include "thumbnailcache.h"

#include <QAbstractItemModel>
#include <QFileSystemWatcher>
#include <QObject>
#include <QImage>
#include <QUrl>
#include <QVariantList>
#include <atomic>
#include <memory>

class FilePicker;
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList albums READ albums NOTIFY albumsChanged)
    Q_PROPERTY(QString activeAlbum READ activeAlbum NOTIFY albumsChanged)
    Q_PROPERTY(bool compareLoading READ compareLoading NOTIFY compareChanged)
    Q_PROPERTY(QAbstractItemModel *photoModel READ photoModel CONSTANT)
    Q_PROPERTY(LibraryPhotoModel *libraryModel READ libraryModel CONSTANT)
    Q_PROPERTY(int selected READ selected NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(QVariantList values READ values NOTIFY changed)
    Q_PROPERTY(int firstEffectControl READ firstEffectControl CONSTANT)
    Q_PROPERTY(QStringList controlLabels READ controlLabels CONSTANT)
    Q_PROPERTY(QVariantList histogram READ histogram NOTIFY changed)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QRectF cropRect READ cropRect NOTIFY changed)
    Q_PROPERTY(QSize dimensions READ dimensions NOTIFY changed)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed)
    Q_PROPERTY(bool dirty READ dirty NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool copyImportActive READ copyImportActive NOTIFY copyImportChanged)
    Q_PROPERTY(bool copyImportCancelling READ copyImportCancelling NOTIFY copyImportChanged)
    Q_PROPERTY(bool sourceReady READ sourceReady NOTIFY changed)
    Q_PROPERTY(bool sourceMissing READ sourceMissing NOTIFY changed)
    Q_PROPERTY(bool sourceChanged READ sourceChanged NOTIFY changed)
    Q_PROPERTY(bool offlinePreviewReady READ offlinePreviewReady NOTIFY changed)
    Q_PROPERTY(bool catalogEnabled READ catalogEnabled NOTIFY catalogChanged)
    Q_PROPERTY(bool catalogSaving READ catalogSaving NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogLoadError READ catalogLoadError NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogSaveError READ catalogSaveError NOTIFY catalogChanged)
    Q_PROPERTY(bool canBackupCatalog READ canBackupCatalog NOTIFY catalogAvailabilityChanged)
    Q_PROPERTY(bool canRestoreCatalog READ canRestoreCatalog NOTIFY catalogAvailabilityChanged)
    Q_PROPERTY(bool catalogTransfer READ catalogTransfer NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogTransferError READ catalogTransferError NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogRecoveryPath READ catalogRecoveryPath NOTIFY catalogChanged)
    Q_PROPERTY(bool detailReady READ detailReady NOTIFY detailChanged)
    Q_PROPERTY(bool detailFailed READ detailFailed NOTIFY detailChanged)
public:
    explicit Backend(QObject *parent = nullptr, qsizetype thumbnailCacheKiB = 64 * 1024);
    PhotoListModel *photoModel() const { return m_library.model(); }
    LibraryPhotoModel *libraryModel() { return &m_library.libraryModel(); }
    QVariantList photos() const;
    QVariantList values() const;
    int firstEffectControl() const { return ::firstEffectControl(); }
    // English source text, one per control in enum order; QML translates it.
    QStringList controlLabels() const;
    QVariantList histogram() const { return m_histogram; }
    QString name() const;
    QSize dimensions() const;
    QRectF cropRect() const;
    int selected() const { return m_library.selected(); }
    int revision() const { return m_revision; }
    bool busy() const { return m_catalog.busy(); }
    bool copyImportActive() const { return bool(m_copyCancellation); }
    bool copyImportCancelling() const { return m_copyCancellation && m_copyCancellation->load(); }
    bool sourceReady() const;
    bool sourceMissing() const;
    // The saved path holds a readable photo of the same size whose bytes no longer match the fingerprint.
    bool sourceChanged() const;
    bool offlinePreviewReady() const { return sourceMissing() && !m_originalPreview.isNull(); }
    bool catalogEnabled() const { return m_catalog.enabled(); }
    bool catalogSaving() const { return m_catalog.saving(); }
    QString catalogLoadError() const { return m_catalog.loadError(); }
    QString catalogSaveError() const { return m_catalog.saveError(); }
    bool canBackupCatalog() const { return m_catalog.canBackup(); }
    bool canRestoreCatalog() const { return m_catalog.canRestore(); }
    bool catalogTransfer() const { return m_catalog.transfer(); }
    QString catalogTransferError() const { return m_catalog.transferError(); }
    QString catalogRecoveryPath() const { return m_catalog.recoveryPath(); }
    void openCatalog(const QString &path, const QList<QUrl> &initialPhotos = {});
    Q_INVOKABLE void retryCatalogSave();
    Q_INVOKABLE void retrySource();
    // Accepts the changed file at the saved path as this photo's original, after the user confirms.
    Q_INVOKABLE void acceptChangedSource();
    Q_INVOKABLE void chooseReplacement();
    Q_INVOKABLE void relinkOriginal(const QUrl &url);
    bool canUndo() const;
    bool canRedo() const;
    bool dirty() const;
    QImage preview() const { return m_preview; }
    QImage cropPreview() const { return m_fullPreview; }
    QImage originalPreview() const { return m_originalPreview; }
    QImage detailImage() const { return m_detailImage; }
    bool detailReady() const { return !m_detailImage.isNull(); }
    bool detailFailed() const { return m_detailFailed; }
    Q_INVOKABLE void setDetailZoom(bool enabled, bool original);
    QImage thumbnail(int index) const;
    Q_INVOKABLE void requestThumbnail(const QString &path);
    Q_INVOKABLE void releaseThumbnail(const QString &path);
    QUrl suggestedExport() const;
    void setPicker(FilePicker *picker);
    Q_INVOKABLE void openPicker();
    Q_INVOKABLE void exportCurrent();
    Q_INVOKABLE void chooseCatalogBackupDestination();
    Q_INVOKABLE void chooseCatalogBackupSource();
    Q_INVOKABLE void createCatalogBackup(const QUrl &url);
    Q_INVOKABLE void restoreCatalogBackup(const QUrl &url);

    Q_INVOKABLE void importPhotos(const QList<QUrl> &urls);
    Q_INVOKABLE void importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix = {});
    Q_INVOKABLE void chooseImportFolder();
    Q_INVOKABLE void scanImportFolder(const QUrl &url);
    Q_INVOKABLE void chooseImportDestination();
    Q_INVOKABLE void cancelCopyImport();
    Q_INVOKABLE void exportPhoto(const QUrl &url);
    Q_INVOKABLE void select(int index);
    Q_INVOKABLE QVariantMap photoCulling(int row) const;
    QVariantList albums() const;
    QString activeAlbum() const { return m_collections.activeAlbum(); }
    Q_INVOKABLE void selectAlbum(const QString &id);
    Q_INVOKABLE void createAlbum(const QString &name);
    Q_INVOKABLE void createSmartCollection(const QString &name);
    Q_INVOKABLE bool canCreateStack(const QStringList &paths) const;
    Q_INVOKABLE QString createStack(const QStringList &paths);
    Q_INVOKABLE QVariantMap photoStack(int row) const;
    Q_INVOKABLE void toggleStack(const QString &id);
    Q_INVOKABLE void unstack(const QString &id);
    Q_INVOKABLE void addPhotoToAlbum(const QString &id, int row);
    Q_INVOKABLE void removePhotoFromAlbum(const QString &id, int row);
    Q_INVOKABLE void toggleQuickCollection(int row);
    Q_INVOKABLE void setComparePaths(const QStringList &paths);
    QImage comparePreview(int slot) const;
    Q_INVOKABLE bool comparePreviewAvailable(int slot) const { return !comparePreview(slot).isNull(); }
    bool compareLoading() const { return m_compareLoading; }
    Q_INVOKABLE void setPhotoCulling(int row, int rating, int flag, int label);
    Q_INVOKABLE int controlMinimum(int control) const;
    Q_INVOKABLE int controlMaximum(int control) const;
    Q_INVOKABLE void adjust(int control, int value);
    Q_INVOKABLE void finishAdjustment();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void reset();
    Q_INVOKABLE void rotate(bool clockwise);
    Q_INVOKABLE void applyCrop(const QRectF &rect);

signals:
    void changed();
    void photoCullingChanged(int row);
    void albumsChanged();
    void compareChanged();
    void detailChanged();
    void busyChanged();
    void thumbnailChanged(const QString &path);
    void catalogChanged();
    void catalogAvailabilityChanged();
    void importDuplicatesSkipped(int count);
    void importDestinationSelected(const QString &path);
    void importFolderScanned(const QVariantList &files);
    void copyImportChanged();
    void copyImportFinished(int completed, int failed, bool cancelled);
    void importSelectionReady(const QList<QUrl> &urls);
    void catalogRestoreSelected(const QUrl &url);
    void catalogRestored();
    void statusChanged(int status);
    void pickerFailed(const QString &message);

private:
    using Photo = PhotoLibrary::Photo;
    void startImport(const QList<QUrl> &urls, const QString &destination, const QString &prefix = {});
    void refresh(bool rebuildBase = true);
    void updateDetail();
    void loadDetail();
    void loadCompare();
    void push(const Adjustments &edits, bool rebuildBase = true);
    void activatePhoto(int index, QImage original = {});
    void loadSelectedPreview();
    void watchSelectedSource();
    void applyCatalog(const CatalogContents &catalog);
    void queueCurrentEdit();
    // Declared first: the other members read the photos and selection it holds.
    PhotoLibrary m_library;
    // Reads the selection when a save starts; albums and the edit state come through callbacks set
    // in the constructor.
    CatalogSession m_catalog;
    // Reads the catalog path and the transfer and preview state through callbacks, so it can come
    // before the members holding them.
    ThumbnailCache m_thumbnails;
    // Reads catalog writability and queues saves through callbacks into the catalog session.
    CollectionsController m_collections;
    enum DetailMode { Fit, OriginalPixels, EditedPixels };
    DetailMode m_detailMode = Fit;
    QImage m_detailImage;
    int m_detailGeneration = 0;
    bool m_loadingDetail = false;
    bool m_detailFailed = false;
    QStringList m_comparePaths;
    QList<QImage> m_comparePreviews;
    int m_compareGeneration = 0;
    bool m_compareLoading = false;
    bool m_compareWorkerActive = false;
    QImage m_originalPreview;
    QImage m_preview;
    QImage m_fullPreview;
    QVariantList m_histogram;
    int m_revision = 0;
    int m_exportSelection = -1;
    QString m_relinkSelection;
    int m_activeControl = -1;
    FilePicker *m_picker = nullptr;
    std::shared_ptr<std::atomic_bool> m_copyCancellation;
    bool m_loadingPreview = false;
    int m_sourceGeneration = 0;
    QFileSystemWatcher m_sourceWatcher;
    // Imported once the catalog opened by openCatalog has loaded.
    QList<QUrl> m_initialPhotos;
};
