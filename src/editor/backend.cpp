#include "backend.h"
#include "lookstore.h"

#include <QtConcurrentRun>

#include <QFutureWatcher>
#include <QThreadPool>

#include "imaging/editfields.h"
#include "imaging/lensprofile.h"
#include <QDate>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <utility>

#include "filepicker.h"
#include "offlinepreview.h"

Backend::Backend(QObject *parent, qsizetype thumbnailCacheKiB)
    : QObject(parent), m_catalog(m_library), m_thumbnails(
          m_library, [this] { return m_catalog.path(); },
          [this] { return !m_catalog.transfer() && !m_originals.loading(); }, thumbnailCacheKiB),
      m_collections(m_library, {[this] { return m_catalog.writable(); },
                                [this] { return m_catalog.transfer(); },
                                [this] {
                                    m_catalog.markAlbumsDirty();
                                    m_catalog.queueSave();
                                },
                                [this](int row) {
                                    m_catalog.enqueuePhoto(m_library.photo(row), {false, false, false, false});
                                    m_catalog.queueSave();
                                },
                                [this] {
                                    m_catalog.markOrdersDirty();
                                    m_catalog.queueSave();
                                }}),
      m_import(m_library, m_catalog), m_originals(m_library, m_catalog, m_thumbnails),
      m_edit(m_library, m_catalog, m_originals), m_side(m_library, m_catalog, m_originals), m_metadata(m_library, m_catalog),
      m_files(m_library, m_catalog, m_collections,
              {[this] { return canEditVersions(); },
               [this] {
                   m_edit.finishAdjustment();
                   // An export picker still open holds a row number, which may no longer name its photo.
                   m_edit.forgetExportSelection();
               },
               [this](const QString &key) { m_thumbnails.remove(key); }}),
      m_batchExport(m_library, m_catalog),
      m_autoMasks(m_edit, m_library), m_watch(m_catalog, m_import) {
    m_watch.setPresetResolvers([this](const QString &name) { return importPreset(name); },
                               [this](const QString &name) { return importMetadataPreset(name); });
    m_catalog.setWatchFoldersProvider([this] { return m_watch.folders(); });
    connect(&m_watch, &WatchFolders::changed, this, &Backend::watchFoldersChanged);
    connect(&m_files, &PhotoFiles::rowsChanged, this, [this](const QString &key) {
        const int row = m_library.rowForKey(key);
        if (m_library.contains(row)) {
            activatePhoto(row);
        } else {
            // The library is empty: nothing is open.
            m_originals.reset();
            m_edit.forgetSelection();
            m_library.setSelected(-1);
            m_originals.watchSelectedSource();
            m_edit.refresh();
            m_catalog.queueSave();
        }
        emit changed();
    });
    connect(&m_files, &PhotoFiles::pathsChanged, this, [this] {
        m_collections.refreshAlbumFilter();
        m_collections.refreshStacks();
        m_originals.watchSelectedSource();
        emit changed();
    });
    connect(&m_files, &PhotoFiles::undoChanged, this, &Backend::fileUndoChanged);
    connect(&m_files, &PhotoFiles::statusChanged, this, &Backend::statusChanged);
    connect(&m_files, &PhotoFiles::finished, this, &Backend::fileOperationFinished);
    connect(&m_autoMasks, &AutoMasks::changed, this, &Backend::autoMasksChanged);
    connect(&m_autoMasks, &AutoMasks::finished, this, &Backend::autoMaskSelected);
    m_catalog.setAlbumsProvider([this] { return m_collections.albumList(); });
    m_catalog.setOrdersProvider([this] { return m_collections.orders(); });
    // A metadata filter or the capture-time order follows edits, capture-time overrides, and source
    // reads (issue #234): every change to a photo is saved, and the open photo's edits refresh it at once.
    connect(&m_catalog, &CatalogSession::catalogChanged, this, [this] { m_library.refreshFacts(); });
    connect(&m_edit, &EditSession::changed, this, [this] { m_library.refreshFacts(m_library.selected()); });
    // Photos a filter or the order can't place until their source metadata is read are read in the
    // background, one at a time, off the GUI thread (issue #234, D4).
    connect(&m_library.libraryModel(), &LibraryPhotoModel::unreadChanged, this,
            [this] { m_metadata.readMissingSources(m_library.libraryModel().unreadKeys()); });
    // No restore or backup while a slider is held or a sidecar write is still to be recorded.
    m_catalog.setTransferGate([this] { return m_edit.activeControl() < 0 && !m_metadata.writing(); });
    connect(&m_catalog, &CatalogSession::busyChanged, this, &Backend::busyChanged);
    connect(&m_catalog, &CatalogSession::catalogAvailabilityChanged, this, &Backend::catalogAvailabilityChanged);
    connect(&m_catalog, &CatalogSession::catalogChanged, this, &Backend::catalogChanged);
    connect(&m_catalog, &CatalogSession::statusChanged, this, &Backend::statusChanged);
    connect(&m_catalog, &CatalogSession::loaded, this, [this](const CatalogContents &catalog) {
        m_startupFallback = false;
        rememberOpenCatalog();
        applyCatalog(catalog);
        m_catalog.setBusy(false);
        if (const auto initialPhotos = std::exchange(m_initialPhotos, {}); !initialPhotos.isEmpty())
            importPhotos(initialPhotos);
    });
    connect(&m_catalog, &CatalogSession::restored, this, &Backend::applyCatalog);
    // The catalog open last couldn't be opened at startup: the default one opens instead (issue #243).
    connect(&m_catalog, &CatalogSession::openFailed, this, [this] {
        if (!std::exchange(m_startupFallback, false))
            return;
        const QString last = m_catalog.path(), error = m_catalog.loadError();
        m_catalog.abandon();
        m_catalog.setNotice(tr("Photo Lab couldn't open the catalog that was open last, %1. %2 "
                               "The default catalog is open instead.").arg(last, error));
        m_catalog.open(m_defaultCatalog);
    });
    connect(&m_catalog, &CatalogSession::switched, this, [this](const CatalogContents &catalog) {
        rememberOpenCatalog();
        applyCatalog(catalog);
        emit catalogSwitched();
    });
    connect(&m_catalog, &CatalogSession::scheduledBackupFinished, this,
            [this](const QString &catalog, const QString &path, const QString &error) {
        if (error.isEmpty()) {
            auto settings = loadCatalogSettings(catalogSettingsPath());
            if (settings.error.isEmpty()) {
                settings.lastBackups.insert(catalogKey(catalog), QDateTime::currentDateTimeUtc());
                // Only catalogs still remembered keep their time.
                settings.lastBackups.removeIf([&](const auto &entry) {
                    return entry.key() != catalogKey(catalog) && !settings.recent.contains(entry.key());
                });
                saveCatalogSettings(catalogSettingsPath(), settings);
            }
            reloadCatalogSettings();
        }
        emit scheduledBackupFinished(path, error);
    });
    connect(&m_catalog, &CatalogSession::catalogRestored, this, &Backend::catalogRestored);
    connect(&m_catalog, &CatalogSession::transferFinished, this, [this] {
        m_metadata.transferFinished();
        m_originals.loadSelectedPreview();
        // A relink or accepted change refreshed the edit during the transfer, when it couldn't read.
        m_originals.loadProfilePreview();
        m_thumbnails.loadNext();
    });
    // The grid and filmstrip follow the row's thumbnailRevision, so only the photo's own tile reloads
    // (issue #244); the signal stays for views of their own, such as the survey.
    connect(&m_thumbnails, &ThumbnailCache::thumbnailChanged, this, [this](const QString &key) {
        m_library.model()->thumbnailChanged(key);
        emit thumbnailChanged(key);
    });
    // Every change to a photo's edits is saved: its thumbnail follows them (issue #244).
    m_catalog.setPhotoQueuedObserver([this](const QString &key) { m_thumbnails.editsChanged(key); });
    connect(&m_collections, &CollectionsController::albumsChanged, this, &Backend::albumsChanged);
    connect(&m_collections, &CollectionsController::photoCullingChanged, this, &Backend::photoCullingChanged);
    connect(&m_import, &ImportController::statusChanged, this, &Backend::statusChanged);
    connect(&m_import, &ImportController::importDuplicatesSkipped, this, &Backend::importDuplicatesSkipped);
    connect(&m_import, &ImportController::importSidecarNotes, this, &Backend::importSidecarNotes);
    connect(&m_import, &ImportController::importDestinationSelected, this, &Backend::importDestinationSelected);
    connect(&m_import, &ImportController::importFolderScanned, this, &Backend::importFolderScanned);
    connect(&m_import, &ImportController::copyImportChanged, this, &Backend::copyImportChanged);
    connect(&m_import, &ImportController::copyImportFinished, this, &Backend::copyImportFinished);
    connect(&m_import, &ImportController::firstPhotoReady, this,
            [this](int row, const QImage &preview) { activatePhoto(row, preview); });
    connect(&m_originals, &OfflineOriginals::sourceUpdated, this, [this] { m_edit.refresh(); });
    // A RAW's camera profile, once chosen, pasted, or undone, is read for the preview after each refresh.
    connect(&m_edit, &EditSession::changed, &m_originals, &OfflineOriginals::loadProfilePreview);
    connect(&m_edit, &EditSession::changed, this, &Backend::readOpenCamera);
    connect(&m_cameraProfiles, &CameraProfiles::listChanged, this, &Backend::cameraProfilesChanged);
    connect(&m_cameraProfiles, &CameraProfiles::addingChanged, this, &Backend::cameraProfilesChanged);
    connect(&m_cameraProfiles, &CameraProfiles::added, this,
            [this](CameraProfiles::Added result, const StoredCameraProfile &profile) {
        const QString photo = std::exchange(m_cameraProfileFor, {});
        // Chosen for the photo it was added for, while it's open, when it's for that camera.
        const bool forThisCamera =
            profile.kind == ProfileKind::Icc || profile.cameraModel.isEmpty() || m_library.selected() < 0 ||
            sameCameraModel(profile.cameraModel, cachedCameraModel(m_library.selectedPhoto().path));
        const bool chosen = result == CameraProfiles::Added::Added && cameraProfileAvailable() &&
                            m_library.selectedPhoto().key() == photo && forThisCamera &&
                            setCameraProfile(profile.id);
        if (result == CameraProfiles::Added::Added) {
            // The open photo, if it has it, reads it again, as choosing it would.
            if (!chosen && m_library.selected() >= 0 &&
                m_library.selectedPhoto().edits().cameraProfile.id == profile.id)
                m_originals.retryProfilePreview(true);
            redevelopAfterStoreChange(profile.id, false);
        }
        emit cameraProfileAdded(int(result), profile.name, profile.cameraModel, chosen);
    });
    m_cameraProfiles.reload();
    // A look added back to the store is developed again by choosing it, below.
    connect(&m_looks, &Looks::listChanged, this, &Backend::looksChanged);
    connect(&m_looks, &Looks::addingChanged, this, &Backend::looksChanged);
    connect(&m_looks, &Looks::added, this, [this](Looks::Added result, const StoredLook &look) {
        const QString photo = std::exchange(m_lookFor, {});
        // Chosen for the photo it was added for, while it's open.
        const bool chosen = result == Looks::Added::Added && lookAvailable() &&
                            m_library.selectedPhoto().key() == photo && setLook(look.id);
        if (result == Looks::Added::Added)
            redevelopAfterStoreChange(look.id, !chosen && m_library.selected() >= 0 &&
                                 m_library.selectedPhoto().edits().look.id == look.id);
        emit lookAdded(int(result), look.name, chosen);
    });
    m_looks.reload();
    connect(&m_originals, &OfflineOriginals::originalLoaded, &m_metadata, &MetadataController::originalLoaded);
    connect(&m_metadata, &MetadataController::metadataChanged, this, &Backend::metadataChanged);
    connect(&m_metadata, &MetadataController::sidecarWriteFinished, this, &Backend::sidecarWriteFinished);
    connect(&m_metadata, &MetadataController::writingChanged, this, [this] {
        emit sidecarWritingChanged();
        emit catalogAvailabilityChanged();
    });
    connect(&m_originals, &OfflineOriginals::relinked, this, [this] {
        m_collections.refreshAlbumFilter();
        m_library.rebuildModel();
        m_collections.refreshStacks();
    });
    connect(&m_edit, &EditSession::changed, this, &Backend::changed);
    connect(&m_edit, &EditSession::changed, &m_side, &SideView::update);
    connect(&m_edit, &EditSession::cropPreviewChanged, this, &Backend::cropPreviewChanged);
    connect(&m_edit, &EditSession::previewChanged, this, &Backend::previewChanged);
    connect(&m_edit, &EditSession::overlayChanged, this, &Backend::overlayChanged);
    connect(&m_side, &SideView::changed, this, &Backend::sideChanged);
    m_batchQueue = new BatchQueueModel(m_batchExport, this);
    connect(&m_batchExport, &BatchExport::progressChanged, this, &Backend::batchExportChanged);
    connect(&m_batchExport, &BatchExport::jobsReset, this, &Backend::batchExportChanged);
    connect(&m_batchExport, &BatchExport::photoExported, this, &Backend::changed);
    // The result replaces the last status and import notes.
    connect(&m_batchExport, &BatchExport::finished, this,
            [this](int written, int skipped, int failed, bool cancelled) {
        emit statusChanged(0);
        emit batchExportFinished(written, skipped, failed, cancelled);
    });
    connect(&m_edit, &EditSession::detailChanged, this, &Backend::detailChanged);
    connect(&m_edit, &EditSession::compareChanged, this, &Backend::compareChanged);
    connect(&m_edit, &EditSession::activeControlChanged, this, &Backend::catalogAvailabilityChanged);
    connect(&m_edit, &EditSession::statusChanged, this, &Backend::statusChanged);
    // Lensfun's database loads once per process, on first use: on a worker, rather than on the GUI
    // thread when the first photo's lens is matched.
    QThreadPool::globalInstance()->start([] { lensprofile::databaseLoaded(); });
    m_catalogSettings = loadCatalogSettings(catalogSettingsPath());
}

void Backend::openCatalog(const QString &path, const QList<QUrl> &initialPhotos) {
    if (path.isEmpty() || catalogEnabled())
        return;
    m_initialPhotos = initialPhotos;
    m_catalog.open(path);
}

void Backend::openStartupCatalog(const QString &defaultPath, const QList<QUrl> &initialPhotos) {
    if (defaultPath.isEmpty() || catalogEnabled())
        return;
    m_rememberCatalogs = true;
    // Through any link, as switching opens catalogs, so two windows lock the same file.
    m_defaultCatalog = catalogKey(defaultPath);
    reloadCatalogSettings();
    QString path = m_defaultCatalog;
    const QString last = m_catalogSettings.current;
    if (!m_catalogSettings.error.isEmpty()) {
        m_catalog.setNotice(tr("%1 The default catalog is open, and Photo Lab won't change that file.")
                                .arg(m_catalogSettings.error));
    } else if (!last.isEmpty() && catalogKey(last) != m_defaultCatalog) {
        if (QFileInfo(last).isFile()) {
            path = catalogKey(last);
            m_startupFallback = true;
        } else {
            m_catalog.setNotice(tr("The catalog that was open last, %1, is missing. The default catalog is open "
                                   "instead.").arg(last));
        }
    }
    openCatalog(path, initialPhotos);
}

void Backend::reloadCatalogSettings() {
    m_catalogSettings = loadCatalogSettings(catalogSettingsPath());
    emit catalogSettingsChanged();
}

void Backend::rememberOpenCatalog() {
    if (!m_rememberCatalogs || m_catalog.path().isEmpty())
        return;
    auto settings = loadCatalogSettings(catalogSettingsPath());
    if (settings.error.isEmpty()) {
        rememberCatalog(settings, m_catalog.path());
        saveCatalogSettings(catalogSettingsPath(), settings);
    }
    reloadCatalogSettings();
}

QVariantList Backend::recentCatalogs() const {
    QVariantList list;
    const QString current = m_catalog.path().isEmpty() ? QString() : catalogKey(m_catalog.path());
    for (const auto &path : m_catalogSettings.recent)
        list.append(QVariantMap{{"path", path},
                                {"name", QFileInfo(path).completeBaseName()},
                                {"current", catalogKey(path) == current},
                                {"missing", !QFileInfo(path).isFile()}});
    return list;
}

bool Backend::canSwitchCatalog() const {
    return m_catalog.canSwitch() && !m_batchExport.active() && !m_import.copyActive() && !m_autoMasks.running();
}

QVariantMap Backend::backupSchedule() const {
    const auto &schedule = m_catalogSettings.backup;
    const QDateTime last = m_catalog.path().isEmpty()
        ? QDateTime() : m_catalogSettings.lastBackups.value(catalogKey(m_catalog.path()));
    return {{"interval", backupIntervalName(schedule.interval)},
            {"folder", schedule.folder},
            {"keep", schedule.keep},
            {"lastBackup", last.isValid() ? last.toString(Qt::ISODate) : QString()},
            {"readable", m_catalogSettings.error.isEmpty()}};
}

void Backend::chooseNewCatalog() {
    if (!m_picker || !canSwitchCatalog())
        return;
    const QString folder = m_catalog.path().isEmpty() ? QDir::homePath() : QFileInfo(m_catalog.path()).absolutePath();
    m_picker->saveNewCatalog(QUrl::fromLocalFile(QDir(folder).filePath(QStringLiteral("New catalog.sqlite3"))));
}

void Backend::chooseCatalogToOpen() {
    if (m_picker && canSwitchCatalog())
        m_picker->openExistingCatalog();
}

bool Backend::openCatalogFile(const QUrl &url) {
    return switchCatalog(url, false);
}

bool Backend::createCatalogFile(const QUrl &url) {
    return switchCatalog(url, true);
}

bool Backend::switchCatalog(const QUrl &url, bool create) {
    if (!url.isLocalFile() || !canSwitchCatalog())
        return false;
    // Through any link to the real file, so its lock is the one every other window takes.
    const QString path = catalogKey(url.toLocalFile());
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != "sqlite3" && suffix != "sqlite") {
        m_catalog.setTransferError(tr("Choose a .sqlite3 or .sqlite file for the catalog."));
        return false;
    }
    if (!m_catalog.path().isEmpty() && path == catalogKey(m_catalog.path()))
        return false;
    m_edit.finishAdjustment();
    m_catalog.switchTo(path, create, dueBackup());
    return true;
}

void Backend::chooseBackupFolder() {
    if (m_picker)
        m_picker->openBackupFolder();
}

QString Backend::setBackupSchedule(const QString &interval, const QString &folder, int keep) {
    const auto chosen = backupIntervalFromName(interval);
    if (!chosen)
        return QStringLiteral("invalid");
    const BackupSchedule schedule{*chosen, folder.isEmpty() ? QString() : QDir::cleanPath(folder), keep};
    if (!isValidBackupSchedule(schedule))
        return QStringLiteral("invalid");
    auto settings = loadCatalogSettings(catalogSettingsPath());
    if (!settings.error.isEmpty()) {
        reloadCatalogSettings();
        return QStringLiteral("unreadable");
    }
    settings.backup = schedule;
    const QString error = saveCatalogSettings(catalogSettingsPath(), settings);
    reloadCatalogSettings();
    return error.isEmpty() ? QStringLiteral("saved") : QStringLiteral("failed");
}

std::optional<BackupSchedule> Backend::dueBackup() const {
    // Only for catalogs opened through the settings: never a screenshot's or a test's own.
    if (!m_rememberCatalogs || m_catalog.path().isEmpty() || !m_catalog.loadError().isEmpty())
        return std::nullopt;
    const auto settings = loadCatalogSettings(catalogSettingsPath());
    if (!settings.error.isEmpty() ||
        !backupDue(settings.backup, settings.lastBackups.value(catalogKey(m_catalog.path())),
                   QDateTime::currentDateTimeUtc()))
        return std::nullopt;
    return settings.backup;
}

bool Backend::backUpCatalogIfDue() {
    const auto schedule = dueBackup();
    return schedule && !m_batchExport.active() && !m_import.copyActive() && m_catalog.startScheduledBackup(*schedule);
}

void Backend::applyCatalog(const CatalogContents &catalog) {
    m_edit.setCompareKeys({});
    m_thumbnails.clear();
    m_originals.reset();
    m_edit.forgetSelection();
    m_side.reset();
    m_collections.replaceAlbums(catalog.albums);
    m_catalog.clearAlbumsDirty();
    // A new generation: in-flight workers retain their slots until completion but their old results are discarded.
    m_library.replaceFromCatalog(catalog);
    m_collections.replaceOrders(catalog.orders);
    m_catalog.clearOrdersDirty();
    // The queue named the photos of the library just replaced.
    m_batchExport.clear();
    // Nothing removed from the replaced catalog can be put back into this one.
    m_files.clear();
    m_collections.refreshStacks();
    emit albumsChanged();
    emit photoCullingChanged(-1);
    m_originals.watchSelectedSource();
    m_edit.refresh();
    m_originals.loadSelectedPreview();
    // The catalog's watch folders, each starting from what its folder holds now (issue #240).
    m_watch.replace(catalog.watchFolders);
    m_catalog.clearWatchFoldersDirty();
}

void Backend::chooseCatalogBackupDestination() {
    if (!m_picker || !canBackupCatalog())
        return;
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString folder = QDir(documents).exists() && !documents.isEmpty() ? documents : QDir::homePath();
    const QString name = QStringLiteral("photolab-%1.sqlite3").arg(QDate::currentDate().toString(Qt::ISODate));
    m_picker->saveCatalogBackup(QUrl::fromLocalFile(QDir(folder).filePath(name)));
}

void Backend::chooseCatalogBackupSource() {
    if (m_picker && canRestoreCatalog())
        m_picker->openCatalogBackup();
}

void Backend::createCatalogBackup(const QUrl &url) {
    m_catalog.createBackup(url);
}

void Backend::restoreCatalogBackup(const QUrl &url) {
    m_catalog.restoreBackup(url);
}

void Backend::requestThumbnail(const QString &key) {
    const bool selected = (sourceReady() || offlinePreviewReady()) && m_library.selectedPhoto().key() == key;
    m_thumbnails.request(key, selected ? m_originals.originalPreview() : QImage());
}

void Backend::releaseThumbnail(const QString &key) {
    m_thumbnails.release(key);
}

void Backend::retrySource() {
    m_originals.retrySource();
}

void Backend::acceptChangedSource() {
    m_originals.acceptChangedSource();
}

void Backend::chooseReplacement() {
    m_originals.chooseReplacement();
}

void Backend::relinkOriginal(const QUrl &url) {
    m_originals.relinkOriginal(url);
}

void Backend::retryCatalogSave() {
    m_catalog.retrySave();
}

QVariantList Backend::photos() const {
    QVariantList list;
    for (const auto &photo : m_library.photos())
        list.append(QFileInfo(photo.path).fileName());
    return list;
}

QString Backend::name() const {
    return m_library.selected() < 0 ? QString() : QFileInfo(m_library.selectedPhoto().path).fileName();
}

QImage Backend::thumbnail(int index) const {
    if (index < 0 || index >= m_library.count())
        return {};
    return m_thumbnails.image(m_library.photo(index).key());
}

std::optional<std::optional<EditPreset>> Backend::importPreset(const QString &name) {
    if (name.isEmpty())
        return std::optional<EditPreset>{};
    readEditPresets();
    const auto *preset = findEditPreset(*m_editPresets, name);
    if (!preset)
        return std::nullopt;
    return std::optional<EditPreset>{*preset};
}

std::optional<std::optional<MetadataPreset>> Backend::importMetadataPreset(const QString &name) {
    if (name.isEmpty())
        return std::optional<MetadataPreset>{};
    readMetadataPresets();
    const auto *preset = findMetadataPreset(*m_metadataPresets, name);
    if (!preset)
        return std::nullopt;
    return std::optional<MetadataPreset>{*preset};
}

bool Backend::importPhotos(const QList<QUrl> &urls, const QString &presetName, const QString &metadataPresetName) {
    const auto preset = importPreset(presetName);
    const auto metadataPreset = importMetadataPreset(metadataPresetName);
    if (!preset || !metadataPreset)
        return false;
    m_import.importPhotos(urls, *preset, *metadataPreset);
    return true;
}

bool Backend::importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix,
                           const QString &presetName, const QString &metadataPresetName,
                           const QString &nameTemplate, bool dateFolders) {
    const auto preset = importPreset(presetName);
    const auto metadataPreset = importMetadataPreset(metadataPresetName);
    if (!preset || !metadataPreset)
        return false;
    m_import.importCopies(urls, destination, prefix, *preset, *metadataPreset, nameTemplate, dateFolders);
    return true;
}

QStringList Backend::copyImportNames(const QList<QUrl> &urls, const QString &destination, const QString &nameTemplate,
                                     bool dateFolders, const QString &metadataPresetName, int limit,
                                     const QString &prefix) {
    const auto metadataPreset = importMetadataPreset(metadataPresetName);
    return m_import.copyNames(urls, destination, nameTemplate, dateFolders,
                              metadataPreset ? *metadataPreset : std::nullopt, limit, prefix);
}

QString Backend::addWatchFolder(const QString &path, bool copy, const QString &destination,
                                const QString &nameTemplate, bool dateFolders, const QString &editPreset,
                                const QString &metadataPreset) {
    return m_watch.add({{}, path, copy, destination, dateFolders, nameTemplate, editPreset, metadataPreset});
}

bool Backend::removeWatchFolder(const QString &id) {
    return m_watch.remove(id);
}

void Backend::chooseWatchFolder() {
    if (m_picker && catalogEnabled() && !m_catalog.transfer())
        m_picker->openWatchFolder();
}

void Backend::chooseImportFolder() {
    m_import.chooseFolder();
}

void Backend::scanImportFolder(const QUrl &url) {
    m_import.scanFolder(url);
}

void Backend::chooseImportDestination() {
    m_import.chooseDestination();
}

void Backend::cancelCopyImport() {
    m_import.cancelCopy();
}

QVariantList Backend::albums() const {
    return m_collections.albums();
}

void Backend::selectAlbum(const QString &id) {
    m_collections.selectAlbum(id);
}

void Backend::createAlbum(const QString &name) {
    m_collections.createAlbum(name);
}

void Backend::createSmartCollection(const QString &name) {
    m_collections.createSmartCollection(name);
}

bool Backend::canCreateStack(const QStringList &keys) const {
    return m_collections.canCreateStack(keys);
}

QString Backend::createStack(const QStringList &keys) {
    return m_collections.createStack(keys);
}

QVariantMap Backend::photoStack(int row) const {
    return m_collections.photoStack(row);
}

void Backend::toggleStack(const QString &id) {
    m_collections.toggleStack(id);
}

void Backend::unstack(const QString &id) {
    m_collections.unstack(id);
}

void Backend::addPhotoToAlbum(const QString &id, int row) {
    m_collections.addPhotoToAlbum(id, row);
}

void Backend::removePhotoFromAlbum(const QString &id, int row) {
    m_collections.removePhotoFromAlbum(id, row);
}

void Backend::toggleQuickCollection(int row) {
    m_collections.toggleQuickCollection(row);
}

QVariantMap Backend::photoCulling(int row) const {
    return m_collections.photoCulling(row);
}

void Backend::setPhotoCulling(int row, int rating, int flag, int label) {
    m_collections.setPhotoCulling(row, rating, flag, label);
}

void Backend::select(int index) {
    if (!m_catalog.transfer() && index >= 0 && index < m_library.count() && index != m_library.selected())
        activatePhoto(index);
}

void Backend::activatePhoto(int index, QImage original) {
    m_edit.finishAdjustment();
    m_originals.select(index, std::move(original));
    m_edit.refresh();
    m_catalog.queueSave();
    m_originals.loadSelectedPreview();
}

void Backend::setPicker(FilePicker *picker) {
    m_picker = picker;
    m_import.setPicker(picker);
    m_originals.setPicker(picker);
    connect(picker, &FilePicker::openSelected, this, &Backend::importSelectionReady);
    connect(picker, &FilePicker::replacementPhotoSelected, &m_originals, &OfflineOriginals::replacementSelected);
    m_edit.setPicker(picker);
    connect(picker, &FilePicker::exportSelected, &m_edit, &EditSession::exportSelected);
    connect(picker, &FilePicker::exportFolderSelected, this, &Backend::exportToFolder);
    connect(picker, &FilePicker::catalogBackupDestinationSelected, this, &Backend::createCatalogBackup);
    connect(picker, &FilePicker::catalogBackupSourceSelected, this, &Backend::catalogRestoreSelected);
    connect(picker, &FilePicker::newCatalogSelected, this, &Backend::createCatalogFile);
    connect(picker, &FilePicker::existingCatalogSelected, this, &Backend::openCatalogFile);
    connect(picker, &FilePicker::backupFolderSelected, this, [this](const QUrl &url) {
        if (url.isLocalFile())
            emit backupFolderSelected(url.toLocalFile());
    });
    connect(picker, &FilePicker::editPresetDestinationSelected, this, &Backend::exportEditPresetTo);
    connect(picker, &FilePicker::editPresetSourceSelected, this, &Backend::importEditPresetFrom);
    connect(picker, &FilePicker::cameraProfileSelected, this, &Backend::addCameraProfileFrom);
    connect(picker, &FilePicker::lookSelected, this, &Backend::addLookFrom);
    connect(picker, &FilePicker::maskModelSelected, this, &Backend::chooseAutoModelFrom);
    connect(picker, &FilePicker::watchFolderSelected, this, [this](const QUrl &url) {
        if (url.isLocalFile())
            emit watchFolderSelected(url.toLocalFile());
    });
    connect(picker, &FilePicker::failed, this, &Backend::pickerFailed);
}

void Backend::openPicker() {
    if (m_picker && !m_catalog.busy() && m_catalog.loadError().isEmpty())
        m_picker->openPhotos();
}

void Backend::setDetailZoom(bool enabled, bool original) {
    m_edit.setDetailZoom(enabled, original);
}

void Backend::setCompareKeys(const QStringList &keys) {
    m_edit.setCompareKeys(keys);
}

namespace {
// The export choices as QML gives them. The location implies the metadata; the watermark is
// {text, position, size, opacity}, each missing value taking the default, its text trimmed.
ExportOptions exportOptions(bool includeMetadata, bool includeLocation, int quality, int longEdge,
                            const QString &nameTemplate, int sharpening, const QVariantMap &watermark,
                            int colorProfile, bool highBitDepth = false) {
    ExportOptions options;
    options.includeMetadata = includeMetadata || includeLocation;
    options.includeLocation = includeLocation;
    options.quality = quality;
    options.longEdge = longEdge;
    options.nameTemplate = nameTemplate;
    options.sharpening = sharpening;
    // A value that isn't a whole number becomes -1, which isValid refuses.
    const auto whole = [&](const char *key, int fallback) {
        const QVariant value = watermark.value(key, fallback);
        bool ok = false;
        const double number = value.toDouble(&ok);
        return ok && number == std::floor(number) && std::abs(number) < 1e6 ? int(number) : -1;
    };
    const Watermark defaults;
    options.watermark.text = watermark.value("text").toString().trimmed();
    options.watermark.position = whole("position", defaults.position);
    options.watermark.size = whole("size", defaults.size);
    options.watermark.opacity = whole("opacity", defaults.opacity);
    options.colorProfile = colorProfile;
    options.highBitDepth = highBitDepth;
    return options;
}

QVariantMap watermarkMap(const Watermark &watermark) {
    return {{"text", watermark.text},
            {"position", watermark.position},
            {"size", watermark.size},
            {"opacity", watermark.opacity}};
}
} // namespace

void Backend::exportPhoto(const QUrl &url, bool includeMetadata, bool includeLocation, int quality, int longEdge,
                          int sharpening, const QVariantMap &watermark, int colorProfile, bool highBitDepth) {
    // The URL is the name; the template only suggests one.
    m_edit.exportPhoto(url, exportOptions(includeMetadata, includeLocation, quality, longEdge, defaultNameTemplate,
                                          sharpening, watermark, colorProfile, highBitDepth));
}

namespace {
bool samePresets(const QList<ExportPreset> &first, const QList<ExportPreset> &second) {
    return std::equal(first.cbegin(), first.cend(), second.cbegin(), second.cend(),
                      [](const ExportPreset &a, const ExportPreset &b) {
                          return a.name == b.name && a.options.includeMetadata == b.options.includeMetadata &&
                                 a.options.includeLocation == b.options.includeLocation &&
                                 a.options.quality == b.options.quality && a.options.longEdge == b.options.longEdge &&
                                 a.options.nameTemplate == b.options.nameTemplate &&
                                 a.options.sharpening == b.options.sharpening &&
                                 a.options.watermark == b.options.watermark &&
                                 a.options.colorProfile == b.options.colorProfile;
                      });
}
} // namespace

void Backend::readExportPresets() {
    // An unreadable file shows no presets; saving refuses to write over it.
    const ExportPresets loaded = loadExportPresets(exportPresetsPath());
    const bool changed = !m_exportPresets || !samePresets(*m_exportPresets, loaded.presets) ||
                         m_exportPresetsReadable != loaded.error.isEmpty();
    m_exportPresets = loaded.presets;
    m_exportPresetsReadable = loaded.error.isEmpty();
    if (changed)
        emit exportPresetsChanged();
}

QVariantList Backend::exportPresets() {
    if (!m_exportPresets) {
        const ExportPresets loaded = loadExportPresets(exportPresetsPath());
        m_exportPresets = loaded.presets;
        m_exportPresetsReadable = loaded.error.isEmpty();
    }
    QVariantList list;
    for (const auto &preset : std::as_const(*m_exportPresets)) {
        list.append(QVariantMap{{"name", preset.name},
                                {"includeMetadata", preset.options.includeMetadata},
                                {"includeLocation", preset.options.includeLocation},
                                {"quality", preset.options.quality},
                                {"longEdge", preset.options.longEdge},
                                {"nameTemplate", preset.options.nameTemplate},
                                {"sharpening", preset.options.sharpening},
                                {"watermark", watermarkMap(preset.options.watermark)},
                                {"colorProfile", preset.options.colorProfile}});
    }
    return list;
}

bool Backend::exportPresetsReadable() {
    exportPresets();
    return m_exportPresetsReadable;
}

int Backend::exportPresetIndex(const QString &name) {
    exportPresets();
    const auto *preset = findExportPreset(*m_exportPresets, name);
    return preset ? int(preset - m_exportPresets->constData()) : -1;
}

void Backend::reloadExportPresets() {
    readExportPresets();
}

QString Backend::writeExportPresets(const std::function<QString(QList<ExportPreset> &)> &change) {
    const QString path = exportPresetsPath();
    auto current = loadExportPresets(path);
    if (!current.error.isEmpty()) {
        readExportPresets();
        return QStringLiteral("unreadable");
    }
    const QString result = change(current.presets);
    if (result == QLatin1String("saved") || result == QLatin1String("deleted")) {
        if (!saveExportPresets(path, current.presets).isEmpty()) {
            readExportPresets();
            return QStringLiteral("failed");
        }
    }
    readExportPresets();
    return result;
}

QString Backend::saveExportPreset(const QString &name, bool includeMetadata, bool includeLocation, int quality,
                                  int longEdge, const QString &nameTemplate, int sharpening,
                                  const QVariantMap &watermark, int colorProfile) {
    if (!isValidPresetName(name))
        return QStringLiteral("invalidName");
    const ExportOptions options =
        exportOptions(includeMetadata, includeLocation, quality, longEdge, nameTemplate, sharpening, watermark,
                      colorProfile);
    if (!options.isValid())
        return QStringLiteral("invalid");
    return writeExportPresets([&](QList<ExportPreset> &presets) {
        const ExportPreset saved{name.trimmed(), options};
        // Replacing keeps the preset's place and takes the new spelling of its name.
        if (const auto *existing = findExportPreset(presets, name))
            presets[existing - presets.constData()] = saved;
        else
            presets.append(saved);
        return QStringLiteral("saved");
    });
}

QString Backend::deleteExportPreset(const QString &name) {
    return writeExportPresets([&](QList<ExportPreset> &presets) {
        const auto *existing = findExportPreset(presets, name);
        if (!existing)
            return QStringLiteral("missing");
        presets.removeAt(existing - presets.constData());
        return QStringLiteral("deleted");
    });
}

void Backend::exportCurrent(bool includeMetadata, bool includeLocation, int quality, int longEdge,
                            const QString &nameTemplate, int sharpening, const QVariantMap &watermark,
                            int colorProfile, bool highBitDepth) {
    m_edit.exportCurrent(
        exportOptions(includeMetadata, includeLocation, quality, longEdge, nameTemplate, sharpening, watermark,
                      colorProfile, highBitDepth));
}

QString Backend::exportNameExample(const QString &nameTemplate) const {
    return QFileInfo(m_edit.suggestedExport(nameTemplate).toLocalFile()).fileName();
}

QList<int> Backend::shownPhotoRows() const {
    const auto &model = m_library.libraryModel();
    QList<int> rows;
    for (int row = 0; row < model.rowCount(); ++row) {
        const int index = m_library.rowForKey(model.keyAt(row));
        if (m_library.contains(index))
            rows.append(index);
    }
    return rows;
}

QString Backend::batchExportNameExample(const QString &nameTemplate, const QString &format) const {
    const QList<int> rows = shownPhotoRows();
    if (rows.isEmpty() || !isValidNameTemplate(nameTemplate) || !isBatchExportFormat(format))
        return {};
    const Photo &photo = m_library.photo(rows.first());
    QString capturedAt = photo.metadata.captureOverride;
    if (capturedAt.isEmpty() && photo.source && photo.source->readOk)
        capturedAt = photo.source->capturedAt;
    return expandNameTemplate(nameTemplate,
                              {QFileInfo(photo.path).completeBaseName(), capturedAt, photo.metadata.title}) +
           '.' + format;
}

void Backend::chooseBatchExportFolder(bool includeMetadata, bool includeLocation, int quality, int longEdge,
                                      const QString &nameTemplate, int sharpening, const QVariantMap &watermark,
                                      int colorProfile, const QString &format, bool highBitDepth) {
    if (!m_picker || m_catalog.busy())
        return;
    // JPEG holds 8 bits, so a JPEG batch reads and develops at 8.
    const ExportOptions options =
        exportOptions(includeMetadata, includeLocation, quality, longEdge, nameTemplate, sharpening, watermark,
                      colorProfile, highBitDepth && format != "jpg");
    m_batchRows = shownPhotoRows();
    if (!options.isValid() || m_batchRows.isEmpty() || !isBatchExportFormat(format)) {
        m_batchRows.clear();
        emit statusChanged(5);
        return;
    }
    m_batchOptions = options;
    m_batchFormat = format;
    m_batchGeneration = m_library.generation();
    m_picker->openExportFolder();
}

void Backend::exportToFolder(const QUrl &url) {
    if (m_batchRows.isEmpty())
        return;
    const QList<int> rows = std::exchange(m_batchRows, {});
    // The rows name photos of the library the choice was made in, and only while nothing else runs.
    if (m_batchGeneration != m_library.generation() || m_catalog.busy()) {
        emit statusChanged(16);
        return;
    }
    if (!url.isLocalFile() || !m_batchExport.start(rows, url.toLocalFile(), m_batchOptions, m_batchFormat))
        emit statusChanged(15);
}

void Backend::retryBatchExport() {
    switch (m_batchExport.retryUnfinished()) {
    case BatchExport::RetryResult::Started:
    case BatchExport::RetryResult::NothingToRetry:
        break;
    case BatchExport::RetryResult::Busy:
    case BatchExport::RetryResult::LibraryReplaced:
        emit statusChanged(16);
        break;
    case BatchExport::RetryResult::FolderUnavailable:
        emit statusChanged(21);
        break;
    }
}

void Backend::adjust(int control, int value) {
    m_edit.adjust(control, value);
}

void Backend::finishAdjustment() {
    m_edit.finishAdjustment();
}

bool Backend::setCurve(int curve, const QVariantList &points) {
    return m_edit.setCurve(curve, points);
}

QVariantList Backend::curveSamples(int curve, int count) const {
    return m_edit.curveSamples(curve, count);
}

bool Backend::autoTone() {
    return m_edit.autoTone();
}

bool Backend::autoUpright(int mode) {
    if (mode < int(upright::Mode::Auto) || mode > int(upright::Mode::Full))
        return false;
    return m_edit.autoUpright(static_cast<upright::Mode>(mode));
}

int Backend::sampleWhiteBalance(double x, double y) {
    return int(m_edit.sampleWhiteBalance(x, y));
}

int Backend::sampleColor(double x, double y) {
    return int(m_edit.sampleColor(x, y));
}

bool Backend::setSampledColor(int index, int field, int value) {
    return m_edit.setSampledColor(index, field, value);
}

bool Backend::removeSampledColor(int index) {
    return m_edit.removeSampledColor(index);
}

QVariantList Backend::pasteGroups() {
    QVariantList list;
    for (const auto &group : editfields::groups())
        list.append(QVariantMap{{"key", QLatin1String(group.key)}, {"label", QLatin1String(group.label)},
                                {"inPresets", group.inPresets}});
    return list;
}

bool Backend::copySettings() {
    return m_edit.copySettings();
}

bool Backend::cameraProfileAvailable() const {
    return sourceReady() && !m_catalog.transfer() && takesCameraProfile(m_library.selectedPhoto().path);
}

QString Backend::photoCamera() const {
    // Only once a worker has read it: the picker shows every profile until then.
    return m_library.selected() < 0 ? QString() : knownCameraModel(m_library.selectedPhoto().path).value_or(QString());
}

QVariantList Backend::cameraProfiles() const {
    QVariantList list;
    for (const auto &profile : m_cameraProfiles.profiles())
        list.append(QVariantMap{{"id", profile.id},
                                {"name", profile.name},
                                {"kind", profile.kind == ProfileKind::Dcp ? "dcp" : "icc"},
                                {"camera", profile.cameraModel}});
    return list;
}

void Backend::addCameraProfile() {
    if (m_picker && cameraProfileAvailable() && !m_cameraProfiles.adding())
        m_picker->openCameraProfile();
}

void Backend::addCameraProfileFrom(const QUrl &url) {
    const QString photo = m_library.selected() < 0 ? QString() : m_library.selectedPhoto().key();
    if (m_cameraProfiles.add(url))
        m_cameraProfileFor = photo;
}

void Backend::redevelopAfterStoreChange(const QString &id, bool openPhoto) {
    // The photo without masks kept for range masks, or being made, may have gone through the file as it
    // was, even when the open photo's edits and decoded preview stay the same (issue #273).
    m_edit.storeChanged();
    if (openPhoto)
        m_edit.refresh();
    // Only views showing a photo with it, so an unrelated change doesn't flicker or reread originals.
    if (m_side.uses(id))
        m_side.rerender();
    if (m_edit.compareUses(id))
        m_edit.reloadCompare();
}

std::optional<lensprofile::Match> Backend::lensMatch() const {
    if (m_library.selected() < 0 || !m_library.selectedPhoto().source)
        return std::nullopt;
    const auto &source = *m_library.selectedPhoto().source;
    // The panel reads the match on every change, slider drags included, so the last one is kept.
    const auto number = [](const std::optional<double> &value) { return value ? QString::number(*value, 'g', 17) : QString(); };
    const QString key = QStringList{source.make, source.model, source.lens, number(source.focalLengthMm),
                                    number(source.fNumber),
                                    source.focalLength35mm ? QString::number(*source.focalLength35mm) : QString()}
                            .join(QChar(0));
    if (!m_lensMatch || key != m_lensMatchKey) {
        m_lensMatch = lensprofile::match(source.make, source.model, source.lens, source.focalLengthMm, source.fNumber,
                                         source.focalLength35mm ? std::optional<double>(*source.focalLength35mm) : std::nullopt);
        m_lensMatchKey = key;
    }
    return m_lensMatch;
}

QVariantMap Backend::lensProfile() const {
    if (m_library.selected() < 0)
        return {};
    const auto &applied = m_library.selectedPhoto().edits().lensProfile;
    if (!applied.isEmpty()) {
        // Rendered from its stored numbers, so the database only adds a note when it no longer
        // lists the entry.
        if (!lensprofile::correctsSomething(applied))
            return {{"state", "inert"},
                    {"name", applied.model},
                    {"text", tr("Profile %1 corrects nothing at this photo's setting; the photo is shown without it.")
                                 .arg(applied.model)}};
        const QString text = tr("Profile: %1, at %2 mm%3")
                                 .arg(applied.model, QString::number(applied.focalLength, 'g', 4),
                                      applied.aperture > 0 ? ", f/" + QString::number(applied.aperture, 'g', 3) : QString());
        return {{"state", "applied"},
                {"name", applied.model},
                {"text", lensprofile::available(applied)
                             ? text
                             : tr("%1 (as stored: the lens database no longer lists it)").arg(text)}};
    }
    const auto match = lensMatch();
    if (!match)
        return {};
    if (!lensprofile::databaseLoaded())
        return {{"state", "none"},
                {"text", tr("Lens profiles are unavailable: Lensfun's lens database wasn't found. Manual corrections only")}};
    if (match->quality == lensprofile::MatchQuality::None)
        return {{"state", "none"},
                {"text", m_library.selectedPhoto().source->lens.trimmed().isEmpty()
                             ? tr("The photo doesn't record its lens: manual corrections only")
                             : tr("No profile for this lens: manual corrections only")}};
    const bool exact = match->quality == lensprofile::MatchQuality::Exact;
    if (match->unusableSetting)
        return {{"state", "unusable"}, {"name", match->name}, {"exact", exact},
                {"text", tr("%1 matches, but the photo's focal length or f-number is out of range.").arg(match->name)}};
    if (match->correctsNothing)
        return {{"state", "nothing"}, {"name", match->name}, {"exact", exact},
                {"text", tr("%1 has nothing to correct at this photo's focal length and aperture: manual corrections only")
                             .arg(match->name)}};
    if (match->choice.isEmpty())
        return {{"state", "noFocal"}, {"name", match->name}, {"exact", exact},
                {"text", tr("%1 matches, but the photo doesn't record its focal length.").arg(match->name)}};
    return {{"state", "match"}, {"name", match->name}, {"exact", exact},
            {"text", exact ? tr("Profile for this lens: %1").arg(match->name)
                           : tr("Closest profile (loose match): %1").arg(match->name)}};
}

bool Backend::applyLensProfile() {
    const auto match = lensMatch();
    if (!match || match->choice.isEmpty())
        return false;
    return m_edit.setLensProfile(match->choice);
}

bool Backend::removeLensProfile() {
    return m_edit.setLensProfile({});
}

bool Backend::lookMissing() const {
    return m_library.selected() >= 0 && lookFileMissing(m_library.selectedPhoto().edits().look);
}

QVariantList Backend::looks() const {
    QVariantList list;
    for (const auto &look : m_looks.looks())
        list.append(QVariantMap{{"id", look.id}, {"name", look.name}, {"size", look.size}});
    return list;
}

bool Backend::setLook(const QString &id) {
    if (id.isEmpty())
        return m_edit.setLook({}, {});
    // Named as the store's list names it, so choosing doesn't read and hash the file here.
    for (const auto &look : m_looks.looks())
        if (look.id == id)
            return m_edit.setLook(id, look.name);
    return false;
}

bool Backend::removeCameraProfile(const QString &id) {
    if (!m_cameraProfiles.remove(id))
        return false;
    const bool open = m_library.selected() >= 0 && m_library.selectedPhoto().edits().cameraProfile.id == id;
    // The open photo's read through it is dropped, so it shows in the built-in color, and missing.
    if (open)
        m_originals.forgetProfilePreview();
    redevelopAfterStoreChange(id, open);
    return true;
}

bool Backend::removeLook(const QString &id) {
    if (!m_looks.remove(id))
        return false;
    redevelopAfterStoreChange(id, m_library.selected() >= 0 && m_library.selectedPhoto().edits().look.id == id);
    return true;
}

bool Backend::setLookAmount(int amount) {
    return m_edit.setLookAmount(amount);
}

void Backend::addLook() {
    if (m_picker && lookAvailable() && !m_looks.adding())
        m_picker->openLook();
}

void Backend::chooseAutoModel(const QString &tab) {
    if (m_picker && !m_autoMasks.checking()) {
        m_modelTab = tab == QLatin1String("depth") ? tab : QStringLiteral("masks");
        m_picker->openMaskModel();
    }
}

void Backend::chooseAutoModelFrom(const QUrl &url) {
    if (url.isLocalFile())
        m_autoMasks.chooseModel(url.toLocalFile(), m_modelTab);
}

void Backend::addLookFrom(const QUrl &url) {
    // Set first: a URL that isn't a file is answered at once.
    const QString previous = std::exchange(m_lookFor, m_library.selected() < 0 ? QString() : m_library.selectedPhoto().key());
    if (!m_looks.add(url))
        m_lookFor = previous;
}

void Backend::readOpenCamera() {
    if (m_library.selected() < 0 || !m_readingCamera.isEmpty())
        return;
    const QString path = m_library.selectedPhoto().path;
    if (knownCameraModel(path))
        return;
    m_readingCamera = path;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        m_readingCamera.clear();
        emit changed();
        // Another photo may have opened meanwhile.
        readOpenCamera();
    });
    watcher->setFuture(QtConcurrent::run([path] { return cachedCameraModel(path); }));
}

bool Backend::sameCamera(const QString &a, const QString &b) const {
    return sameCameraModel(a, b);
}

bool Backend::setCameraProfile(const QString &id) {
    if (!m_edit.setCameraProfile(id))
        return false;
    // Choosing it again, once back in the store, reads it again.
    m_originals.retryProfilePreview();
    return true;
}

int Backend::pasteSettings(const QStringList &keys, const QStringList &groups) {
    return m_edit.pasteSettings(keys, groups);
}

int Backend::pasteToCurrent(const QStringList &groups) {
    if (m_library.selected() < 0)
        return -1;
    return m_edit.pasteSettings({m_library.selectedPhoto().key()}, groups);
}

void Backend::readEditPresets() {
    const EditPresets loaded = loadEditPresets(editPresetsPath());
    const auto names = [](const QList<EditPreset> &presets) {
        QList<std::pair<QString, QStringList>> list;
        for (const auto &preset : presets)
            list.append({preset.name, preset.groups});
        return list;
    };
    const bool changed = !m_editPresets || names(*m_editPresets) != names(loaded.presets) ||
                         m_editPresetsReadable != loaded.error.isEmpty();
    m_editPresets = loaded.presets;
    m_editPresetsReadable = loaded.error.isEmpty();
    if (changed)
        emit editPresetsChanged();
}

QVariantList Backend::editPresets() {
    if (!m_editPresets) {
        const EditPresets loaded = loadEditPresets(editPresetsPath());
        m_editPresets = loaded.presets;
        m_editPresetsReadable = loaded.error.isEmpty();
    }
    QVariantList list;
    for (const auto &preset : std::as_const(*m_editPresets))
        list.append(QVariantMap{{"name", preset.name}, {"groups", preset.groups}});
    return list;
}

bool Backend::editPresetsReadable() {
    editPresets();
    return m_editPresetsReadable;
}

void Backend::reloadEditPresets() {
    readEditPresets();
}

QString Backend::writeEditPresets(const std::function<QString(QList<EditPreset> &)> &change) {
    const QString path = editPresetsPath();
    auto current = loadEditPresets(path);
    if (!current.error.isEmpty()) {
        readEditPresets();
        return QStringLiteral("unreadable");
    }
    const QString result = change(current.presets);
    if (result == QLatin1String("saved") || result == QLatin1String("deleted") || result == QLatin1String("imported")) {
        if (!saveEditPresets(path, current.presets).isEmpty()) {
            readEditPresets();
            return QStringLiteral("failed");
        }
    }
    readEditPresets();
    return result;
}

QString Backend::saveEditPreset(const QString &name, const QStringList &groups) {
    if (!isValidPresetName(name))
        return QStringLiteral("invalidName");
    m_edit.finishAdjustment();
    const auto current = m_edit.currentSettings();
    if (!current)
        return QStringLiteral("noPhoto");
    const auto preset = makeEditPreset(name, groups, current->second, current->first);
    if (!preset)
        return QStringLiteral("invalid");
    return writeEditPresets([&](QList<EditPreset> &presets) {
        // Replacing keeps the preset's place and takes the new spelling of its name.
        if (const auto *existing = findEditPreset(presets, name))
            presets[existing - presets.constData()] = *preset;
        else
            presets.append(*preset);
        return QStringLiteral("saved");
    });
}

QString Backend::deleteEditPreset(const QString &name) {
    return writeEditPresets([&](QList<EditPreset> &presets) {
        const auto *existing = findEditPreset(presets, name);
        if (!existing)
            return QStringLiteral("missing");
        presets.removeAt(existing - presets.constData());
        return QStringLiteral("deleted");
    });
}

int Backend::applyEditPreset(const QString &name, const QStringList &keys) {
    // The file as it is now, so a preset changed by another window applies as saved.
    readEditPresets();
    const auto *preset = findEditPreset(*m_editPresets, name);
    if (!preset)
        return -1;
    return m_edit.applySettings(keys, preset->edits, preset->size, preset->groups);
}

int Backend::applyEditPresetToCurrent(const QString &name) {
    if (m_library.selected() < 0)
        return -1;
    return applyEditPreset(name, {m_library.selectedPhoto().key()});
}

void Backend::chooseEditPresetExport(const QString &name) {
    readEditPresets();
    const auto *preset = findEditPreset(*m_editPresets, name);
    if (!m_picker || !preset)
        return;
    m_presetToExport = preset->name;
    // The name as a file name: letters, digits, spaces, dashes, and underscores, the rest as dashes.
    QString base;
    for (const QChar c : preset->name)
        base += c.isLetterOrNumber() || c == ' ' || c == '-' || c == '_' ? c : QChar('-');
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString folder = QDir(documents).exists() && !documents.isEmpty() ? documents : QDir::homePath();
    m_picker->saveEditPreset(QUrl::fromLocalFile(QDir(folder).filePath(base.trimmed() + ".json")));
}

void Backend::chooseEditPresetImport() {
    if (m_picker)
        m_picker->openEditPreset();
}

void Backend::exportEditPresetTo(const QUrl &url) {
    const QString name = std::exchange(m_presetToExport, {});
    readEditPresets();
    if (!m_editPresetsReadable) {
        emit editPresetFileFinished(QStringLiteral("unreadable"), name);
        return;
    }
    const auto *preset = findEditPreset(*m_editPresets, name);
    if (name.isEmpty() || !preset || !url.isLocalFile() ||
        !writeEditPresetFile(url.toLocalFile(), *preset).isEmpty()) {
        emit editPresetFileFinished(QStringLiteral("exportFailed"), name);
        return;
    }
    emit editPresetFileFinished(QStringLiteral("exported"), preset->name);
}

void Backend::importEditPresetFrom(const QUrl &url) {
    const auto read = url.isLocalFile() ? readEditPresetFile(url.toLocalFile()) : EditPresetFile{{}, "notPreset"};
    if (!read.preset) {
        emit editPresetFileFinished(read.error, {});
        return;
    }
    const QString result = writeEditPresets([&](QList<EditPreset> &presets) {
        // An import never replaces a preset: the user renames or deletes theirs first.
        if (findEditPreset(presets, read.preset->name))
            return QStringLiteral("exists");
        presets.append(*read.preset);
        return QStringLiteral("imported");
    });
    emit editPresetFileFinished(result, read.preset->name);
}

void Backend::readMetadataPresets() {
    const MetadataPresets loaded = loadMetadataPresets(metadataPresetsPath());
    const auto contents = [](const QList<MetadataPreset> &presets) {
        QList<std::pair<QString, QMap<QString, QString>>> list;
        for (const auto &preset : presets)
            list.append({preset.name, preset.fields});
        return list;
    };
    const bool changed = !m_metadataPresets || contents(*m_metadataPresets) != contents(loaded.presets) ||
                         m_metadataPresetsReadable != loaded.error.isEmpty();
    m_metadataPresets = loaded.presets;
    m_metadataPresetsReadable = loaded.error.isEmpty();
    if (changed)
        emit metadataPresetsChanged();
}

QVariantList Backend::metadataPresets() {
    if (!m_metadataPresets) {
        const MetadataPresets loaded = loadMetadataPresets(metadataPresetsPath());
        m_metadataPresets = loaded.presets;
        m_metadataPresetsReadable = loaded.error.isEmpty();
    }
    QVariantList list;
    for (const auto &preset : std::as_const(*m_metadataPresets)) {
        QVariantMap fields;
        for (auto it = preset.fields.cbegin(); it != preset.fields.cend(); ++it)
            fields.insert(it.key(), it.value());
        list.append(QVariantMap{{"name", preset.name}, {"fields", fields}});
    }
    return list;
}

bool Backend::metadataPresetsReadable() {
    metadataPresets();
    return m_metadataPresetsReadable;
}

void Backend::reloadMetadataPresets() {
    readMetadataPresets();
}

QStringList Backend::metadataPresetFieldKeys() const {
    return metadataPresetFields();
}

QString Backend::writeMetadataPresets(const std::function<QString(QList<MetadataPreset> &)> &change) {
    const QString path = metadataPresetsPath();
    auto current = loadMetadataPresets(path);
    if (!current.error.isEmpty()) {
        readMetadataPresets();
        return QStringLiteral("unreadable");
    }
    const QString result = change(current.presets);
    if (result == QLatin1String("saved") || result == QLatin1String("deleted")) {
        if (!saveMetadataPresets(path, current.presets).isEmpty()) {
            readMetadataPresets();
            return QStringLiteral("failed");
        }
    }
    readMetadataPresets();
    return result;
}

QString Backend::saveMetadataPreset(const QString &name, const QVariantMap &fields) {
    if (!isValidPresetName(name))
        return QStringLiteral("invalidName");
    QMap<QString, QString> values;
    for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
        if (it.value().typeId() != QMetaType::QString)
            return QStringLiteral("invalid");
        values.insert(it.key(), it.value().toString());
    }
    const auto preset = makeMetadataPreset(name, values);
    if (!preset)
        return QStringLiteral("invalid");
    return writeMetadataPresets([&](QList<MetadataPreset> &presets) {
        // Replacing keeps the preset's place and takes the new spelling of its name.
        if (const auto *existing = findMetadataPreset(presets, name))
            presets[existing - presets.constData()] = *preset;
        else
            presets.append(*preset);
        return QStringLiteral("saved");
    });
}

QString Backend::deleteMetadataPreset(const QString &name) {
    return writeMetadataPresets([&](QList<MetadataPreset> &presets) {
        const auto *existing = findMetadataPreset(presets, name);
        if (!existing)
            return QStringLiteral("missing");
        presets.removeAt(existing - presets.constData());
        return QStringLiteral("deleted");
    });
}

int Backend::applyMetadataPreset(const QString &name, const QStringList &keys) {
    // The file as it is now, so a preset changed by another window applies as saved.
    readMetadataPresets();
    const auto *preset = findMetadataPreset(*m_metadataPresets, name);
    if (!preset)
        return -1;
    return m_metadata.applyPreset(*preset, keys);
}

QVariantMap Backend::undoPaste() {
    const auto [reverted, skipped] = m_edit.undoPaste();
    return {{"reverted", reverted}, {"skipped", skipped}};
}

QVariantList Backend::historySteps() const {
    QHash<QString, QString> labels;
    for (const auto &group : editfields::groups())
        labels.insert(group.key, group.label);
    labels.insert(QStringLiteral("lensBlur"), QStringLiteral(QT_TRANSLATE_NOOP("editfields", "Lens blur")));
    QVariantList steps;
    for (const auto &changed : m_edit.historyChanges()) {
        QStringList names;
        for (const auto &key : changed)
            names.append(labels.value(key));
        steps.append(QVariantMap{{"groups", names}});
    }
    return steps;
}

QVariantList Backend::snapshots() const {
    QVariantList list;
    for (const auto &snapshot : m_edit.snapshots())
        list.append(QVariantMap{{"name", snapshot.name}, {"createdAt", snapshot.createdAt}, {"id", snapshot.id}});
    return list;
}

QVariantList Backend::versions() const {
    QVariantList list;
    if (m_library.selected() < 0)
        return list;
    const auto &open = m_library.selectedPhoto();
    if (open.id.isEmpty())
        return list;
    for (const auto &photo : m_library.photos())
        if (photo.path == open.path && photo.id != open.id && !photo.id.isEmpty())
            list.append(QVariantMap{{"key", photo.key()}, {"name", photo.versionName}});
    return list;
}

bool Backend::setSideView(int view) {
    return m_side.setView(view);
}

bool Backend::toggleSideView(int view) {
    return m_side.setView(m_side.view() == view ? SideView::None : view);
}

bool Backend::setBefore(int kind, const QVariant &value) {
    if (kind == SideView::Snapshot) {
        const auto snapshots = m_edit.snapshots();
        const int index = value.toInt();
        if (index < 0 || index >= snapshots.size())
            return false;
        return m_side.setBefore(kind, snapshots[index].id);
    }
    return m_side.setBefore(kind, value.toString());
}

bool Backend::setReference(const QString &key) {
    return m_side.setReference(key);
}

bool Backend::pinReference() {
    if (m_library.selected() < 0)
        return false;
    const QString key = m_library.selectedPhoto().key();
    return m_side.setReference(m_side.referenceKey() == key ? QString() : key);
}

bool Backend::isVirtualCopy() const {
    return m_library.selected() >= 0 && !m_library.selectedPhoto().copyOf.isEmpty();
}

QString Backend::photoKey() const {
    return m_library.selected() >= 0 ? m_library.selectedPhoto().key() : QString();
}

QString Backend::versionName() const {
    return m_library.selected() >= 0 ? m_library.selectedPhoto().versionName : QString();
}

bool Backend::canEditVersions() const {
    // A sidecar write holds a generation, which removing a copy would advance under it.
    return m_catalog.writable() && !m_catalog.busy() && !m_catalog.transfer() && !m_batchExport.active() &&
           !m_import.copyActive() && !m_metadata.writing();
}

int Backend::addVirtualCopy(int row) {
    if (!canEditVersions() || !m_library.contains(row))
        return -1;
    const auto &source = m_library.photo(row);
    if (source.id.isEmpty())
        return -1;
    const QString original = source.copyOf.isEmpty() ? source.id : source.copyOf;
    QSet<QString> taken;
    for (const auto &photo : m_library.photos())
        if (photo.copyOf == original)
            taken.insert(photo.versionName.toCaseFolded());
    int number = 1;
    while (taken.contains(tr("Copy %1").arg(number).toCaseFolded()))
        ++number;

    PhotoLibrary::Photo copy = source;
    copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    copy.copyOf = original;
    copy.versionName = tr("Copy %1").arg(number);
    copy.history = {source.edits()};
    copy.step = 0;
    copy.snapshots.clear();
    copy.exported = {};
    copy.sidecarState = PhotoLibrary::SidecarUnknown;
    copy.sidecarName.clear();
    copy.sidecarConflict = false;
    copy.sidecarConflictSha256.clear();
    // The copy checks its file against the same fingerprint (even one whose preview was evicted), so
    // a changed file stays changed for it too. A source never fingerprinted gives none, like itself.
    if (!readOfflinePreview(m_catalog.path(), source.id, false).fingerprint.isEmpty() &&
        !copyOfflinePreview(m_catalog.path(), source.id, copy.id))
        return -1;
    CatalogPhoto record{copy.id, copy.path, copy.size, copy.edits(), QFileInfo(copy.path).dir().absolutePath(),
                        copy.culling};
    record.pngExifOrientation = copy.pngExifOrientation;
    record.history = copy.catalogHistory();
    record.snapshots = QList<CatalogSnapshot>{};
    record.metadata = copy.metadata;
    record.source = copy.source;
    record.copyOf = copy.copyOf;
    record.versionName = copy.versionName;
    m_catalog.enqueue(record);
    const int added = m_library.count();
    m_library.append({copy});
    const QString album = m_collections.activeAlbum();
    if (!album.isEmpty())
        m_collections.addPhotoToAlbum(album, added);
    m_catalog.queueSave();
    return added;
}

bool Backend::createVirtualCopy() {
    if (m_library.selected() < 0)
        return false;
    m_edit.finishAdjustment();
    const int row = addVirtualCopy(m_library.selected());
    if (row < 0)
        return false;
    activatePhoto(row);
    emit changed();
    return true;
}

int Backend::createVirtualCopies(const QStringList &keys) {
    if (!canEditVersions())
        return -1;
    m_edit.finishAdjustment();
    QList<int> rows;
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (m_library.contains(row) && !rows.contains(row))
            rows.append(row);
    }
    int made = 0;
    for (const int row : std::as_const(rows))
        made += addVirtualCopy(row) >= 0;
    if (made > 0)
        emit changed();
    return made;
}

bool Backend::removeVirtualCopy(const QString &key) {
    if (!canEditVersions() || !isVirtualCopy() || m_library.selectedPhoto().key() != key)
        return false;
    m_edit.finishAdjustment();
    const int row = m_library.selected();
    const auto photo = m_library.selectedPhoto();
    CatalogPhoto record{photo.id, photo.path, photo.size, photo.edits(), {}, photo.culling};
    record.copyOf = photo.copyOf;
    record.versionName = photo.versionName;
    record.remove = true;
    m_collections.forgetPhoto(photo.id);
    m_thumbnails.remove(photo.key());
    m_catalog.enqueue(record);
    // An export picker still open holds a row number, which no longer names this photo.
    m_edit.forgetExportSelection();
    m_library.removeAt(row);
    const int original = m_library.rowForKey(photo.copyOf);
    activatePhoto(m_library.contains(original) ? original : 0);
    emit changed();
    return true;
}

bool Backend::goToHistoryStep(int step) {
    return m_edit.goToStep(step);
}

QString Backend::saveSnapshot(const QString &name) {
    return m_edit.saveSnapshot(name);
}

QString Backend::renameSnapshot(int index, const QString &name) {
    return m_edit.renameSnapshot(index, name);
}

bool Backend::restoreSnapshot(int index) {
    return m_edit.restoreSnapshot(index);
}

bool Backend::deleteSnapshot(int index) {
    return m_edit.deleteSnapshot(index);
}

void Backend::undo() {
    m_edit.undo();
}

void Backend::redo() {
    m_edit.redo();
}

void Backend::reset() {
    m_edit.reset();
}

void Backend::rotate(bool clockwise) {
    m_edit.rotate(clockwise);
}

EditSession::Geometry Backend::geometryOf(const QVariantMap &geometry) {
    return {geometry.value("straighten").toInt(), geometry.value("flipHorizontal").toBool(),
            geometry.value("flipVertical").toBool(), geometry.value("vertical").toInt(),
            geometry.value("horizontal").toInt()};
}

PhotoWarp Backend::warpOf(const QVariantMap &geometry) {
    return {geometry.value("straighten").toInt(), geometry.value("vertical").toInt(),
            geometry.value("horizontal").toInt()};
}

void Backend::applyCropGeometry(const QRectF &rect, int aspectWidth, int aspectHeight, const QVariantMap &geometry) {
    m_edit.applyCrop(rect, QSize(aspectWidth, aspectHeight), geometryOf(geometry));
}

QVariant Backend::unwarpPoint(QPointF shown, const QVariantMap &geometry) const {
    const auto point = m_edit.unwarpPoint(shown, warpOf(geometry));
    return point ? QVariant(*point) : QVariant();
}

QVariantMap Backend::solveGuides(const QVariantList &lines, const QVariantMap &geometry, const QVariantMap &axes) const {
    QList<GuideLine> guides;
    for (const auto &value : lines) {
        const auto line = value.toMap();
        guides << GuideLine{QPointF(line.value("x1").toDouble(), line.value("y1").toDouble()),
                            QPointF(line.value("x2").toDouble(), line.value("y2").toDouble()),
                            line.value("upright").toBool()};
    }
    const WarpAxes asked{axes.value("straighten").toBool(), axes.value("vertical").toBool(),
                         axes.value("horizontal").toBool()};
    WarpAxes able;
    const PhotoWarp solved = m_edit.solveGuides(guides, warpOf(geometry), asked, &able);
    QVariantMap result = geometry;
    result.insert("straighten", solved.straighten);
    result.insert("vertical", solved.vertical);
    result.insert("horizontal", solved.horizontal);
    // A tilt asked for that the lines couldn't tell: two of a kind too close and too nearly parallel.
    result.insert("tiltRefused", (asked.vertical && !able.vertical) || (asked.horizontal && !able.horizontal));
    return result;
}

void Backend::applyCrop(const QRectF &rect, int aspectWidth, int aspectHeight) {
    m_edit.applyCrop(rect, QSize(aspectWidth, aspectHeight));
}

QVariantMap Backend::scopes() const {
    const ScopeReading &reading = m_edit.scopes();
    const auto scaled = [](const auto &counts, int peak) {
        QVariantList list;
        list.reserve(int(counts.size()));
        for (const int count : counts)
            list.append(peak ? double(count) / peak : 0.0);
        return list;
    };
    const int rgbPeak = std::max({*std::max_element(reading.red.begin(), reading.red.end()),
                                  *std::max_element(reading.green.begin(), reading.green.end()),
                                  *std::max_element(reading.blue.begin(), reading.blue.end())});
    const int scopePeak = *std::max_element(reading.vectorscope.begin(), reading.vectorscope.end());
    const double pixels = std::max<qint64>(1, reading.pixels);
    return {{"red", scaled(reading.red, rgbPeak)},
            {"green", scaled(reading.green, rgbPeak)},
            {"blue", scaled(reading.blue, rgbPeak)},
            {"vectorscope", scaled(reading.vectorscope, scopePeak)},
            {"highlights", reading.clippedHighlights / pixels},
            {"shadows", reading.clippedShadows / pixels}};
}
