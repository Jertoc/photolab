#include "backend.h"
#include <QDateTime>
#include <QDir>
#include <QEventLoopLocker>
#include <QFutureWatcher>
#include <QLockFile>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "filepicker.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "originalcheck.h"

namespace {
const QSize previewBounds(1280, 1280);

}

Backend::Backend(QObject *parent, qsizetype thumbnailCacheKiB)
    : QObject(parent), m_catalog(m_library), m_thumbnails(
          m_library, [this] { return m_catalog.path(); },
          [this] { return !m_catalog.transfer() && !m_loadingPreview; }, thumbnailCacheKiB),
      m_collections(m_library, {[this] { return m_catalog.writable(); },
                                [this] { return m_catalog.transfer(); },
                                [this] {
                                    m_catalog.markAlbumsDirty();
                                    m_catalog.queueSave();
                                },
                                [this](int row) {
                                    const auto &photo = m_library.photo(row);
                                    m_catalog.enqueue({photo.id, photo.path, photo.size, photo.edits(), "",
                                                       photo.culling});
                                    m_catalog.queueSave();
                                }}),
      m_import(m_library, m_catalog) {
    m_catalog.setAlbumsProvider([this] { return m_collections.albumList(); });
    m_catalog.setTransferGate([this] { return m_activeControl < 0; });
    connect(&m_catalog, &CatalogSession::busyChanged, this, &Backend::busyChanged);
    connect(&m_catalog, &CatalogSession::catalogAvailabilityChanged, this, &Backend::catalogAvailabilityChanged);
    connect(&m_catalog, &CatalogSession::catalogChanged, this, &Backend::catalogChanged);
    connect(&m_catalog, &CatalogSession::statusChanged, this, &Backend::statusChanged);
    connect(&m_catalog, &CatalogSession::loaded, this, [this](const CatalogContents &catalog) {
        applyCatalog(catalog);
        m_catalog.setBusy(false);
        if (const auto initialPhotos = std::exchange(m_initialPhotos, {}); !initialPhotos.isEmpty())
            importPhotos(initialPhotos);
    });
    connect(&m_catalog, &CatalogSession::restored, this, &Backend::applyCatalog);
    connect(&m_catalog, &CatalogSession::catalogRestored, this, &Backend::catalogRestored);
    connect(&m_catalog, &CatalogSession::transferFinished, this, [this] {
        loadSelectedPreview();
        m_thumbnails.loadNext();
    });
    connect(&m_thumbnails, &ThumbnailCache::thumbnailChanged, this, &Backend::thumbnailChanged);
    connect(&m_collections, &CollectionsController::albumsChanged, this, &Backend::albumsChanged);
    connect(&m_collections, &CollectionsController::photoCullingChanged, this, &Backend::photoCullingChanged);
    connect(&m_import, &ImportController::statusChanged, this, &Backend::statusChanged);
    connect(&m_import, &ImportController::importDuplicatesSkipped, this, &Backend::importDuplicatesSkipped);
    connect(&m_import, &ImportController::importDestinationSelected, this, &Backend::importDestinationSelected);
    connect(&m_import, &ImportController::importFolderScanned, this, &Backend::importFolderScanned);
    connect(&m_import, &ImportController::copyImportChanged, this, &Backend::copyImportChanged);
    connect(&m_import, &ImportController::copyImportFinished, this, &Backend::copyImportFinished);
    connect(&m_import, &ImportController::firstPhotoReady, this,
            [this](int row, const QImage &preview) { activatePhoto(row, preview); });
    connect(&m_sourceWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
        if (m_library.selected() < 0 || m_catalog.transfer() || m_library.selectedPhoto().path != path)
            return;
        ++m_sourceGeneration;
        m_originalPreview = {};
        m_library.selectedPhoto().missing = false;
        m_thumbnails.remove(path);
        refresh();
        loadSelectedPreview();
    });
}

bool Backend::sourceReady() const {
    return m_library.selected() >= 0 && !m_library.selectedPhoto().missing && !m_originalPreview.isNull();
}

bool Backend::sourceMissing() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().missing;
}

bool Backend::sourceChanged() const {
    return sourceMissing() && m_library.selectedPhoto().changed;
}

void Backend::openCatalog(const QString &path, const QList<QUrl> &initialPhotos) {
    if (path.isEmpty() || catalogEnabled())
        return;
    m_initialPhotos = initialPhotos;
    m_catalog.open(path);
}

void Backend::applyCatalog(const CatalogContents &catalog) {
    setComparePaths({});
    m_thumbnails.clear();
    m_originalPreview = {};
    m_exportSelection = -1;
    m_relinkSelection.clear();
    m_activeControl = -1;
    m_collections.replaceAlbums(catalog.albums);
    m_catalog.clearAlbumsDirty();

    QList<Photo> photos;
    int selected = -1;
    for (const auto &record : catalog.photos) {
        Photo photo;
        photo.path = record.path;
        photo.id = record.id;
        photo.size = record.size;
        photo.culling = record.culling;
        photo.history = {record.edits};
        if (record.id == catalog.selection)
            selected = photos.size();
        photos.append(std::move(photo));
    }
    if (!photos.isEmpty() && selected < 0)
        selected = 0;
    // A new generation: in-flight workers retain their slots until completion but their old results are discarded.
    m_library.replace(std::move(photos), selected);
    m_collections.refreshStacks();
    emit albumsChanged();
    emit photoCullingChanged(-1);
    watchSelectedSource();
    refresh();
    loadSelectedPreview();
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

void Backend::watchSelectedSource() {
    const QString path = m_library.selected() >= 0 ? m_library.selectedPhoto().path : QString{};
    const auto watched = m_sourceWatcher.files();
    if (watched.contains(path))
        return;
    if (!watched.isEmpty())
        m_sourceWatcher.removePaths(watched);
    if (QFileInfo(path).isFile())
        m_sourceWatcher.addPath(path);
}

void Backend::loadSelectedPreview() {
    if (m_loadingPreview || m_catalog.transfer() || !m_catalog.loadError().isEmpty() ||
        m_library.selected() < 0 || sourceReady() || sourceMissing())
        return;

    m_loadingPreview = true;
    const auto &photo = m_library.selectedPhoto();
    struct Preview {
        QImage image;
        bool missing = false;
        bool changed = false;
    };
    auto *watcher = new QFutureWatcher<Preview>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, index = m_library.selected(), generation = m_library.generation(),
             sourceGeneration = m_sourceGeneration, path = photo.path] {
        const auto preview = watcher->result();
        watcher->deleteLater();
        m_loadingPreview = false;
        if (generation == m_library.generation() && sourceGeneration == m_sourceGeneration &&
            index == m_library.selected() && m_library.photo(index).path == path) {
            m_library.photo(index).missing = preview.missing;
            m_library.photo(index).changed = preview.changed;
            m_originalPreview = preview.image;
            watchSelectedSource();
            m_thumbnails.offer(path, preview.image);
            refresh();
        }
        loadSelectedPreview();
        m_thumbnails.loadNext();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, expectedSize = photo.size,
                                         id = photo.id, catalog = m_catalog.path()] {
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path);
        const auto cached = readOfflinePreview(catalog, id);
        const bool matches = sourceMatches(catalog, id, cached, source);
        if (image.size() == expectedSize && matches && sameFileVersion(source, QFileInfo(path))) {
            if (cached.image.isNull()) {
                // A verified fingerprint is reused for an evicted preview instead of hashing again.
                if (cached.fingerprint.isEmpty())
                    cacheOriginal(catalog, id, source, image);
                else
                    saveOfflinePreview(catalog, id, {cached.fingerprint, resizedPreview(image, QSize(512, 512))});
                pruneOfflinePreviews(catalog);
            }
            return Preview{resizedPreview(image, previewBounds), false};
        }
        // A same-size photo with different bytes was usually rewritten in place, for example by a metadata
        // editor. It stays offline until the user confirms it with acceptChangedSource().
        const bool changed = !matches && !image.isNull() && image.size() == expectedSize &&
                             sameFileVersion(source, QFileInfo(path));
        return Preview{cached.image, true, changed};
    }));
}

void Backend::requestThumbnail(const QString &path) {
    const bool selected = (sourceReady() || offlinePreviewReady()) && m_library.selectedPhoto().path == path;
    m_thumbnails.request(path, selected ? m_originalPreview : QImage());
}

void Backend::releaseThumbnail(const QString &path) {
    m_thumbnails.release(path);
}

void Backend::retrySource() {
    if (m_catalog.transfer() || !sourceMissing())
        return;
    m_thumbnails.remove(m_library.selectedPhoto().path);
    m_originalPreview = {};
    m_library.selectedPhoto().missing = false;
    m_library.selectedPhoto().changed = false;
    refresh();
    loadSelectedPreview();
}

void Backend::acceptChangedSource() {
    if (!sourceChanged() || !canBackupCatalog())
        return;
    m_catalog.beginTransfer();
    struct Accepted {
        QString error;
        QImage preview;
    };
    auto *watcher = new QFutureWatcher<Accepted>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    const auto photo = m_library.selectedPhoto();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, id = photo.id] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.error.isEmpty() && m_library.selected() >= 0 && m_library.selectedPhoto().id == id) {
            auto &selected = m_library.selectedPhoto();
            m_thumbnails.remove(selected.path);
            selected.missing = false;
            selected.changed = false;
            m_originalPreview = result.preview;
            // Replace a thumbnail already on screen with the accepted file's.
            m_thumbnails.offer(selected.path, result.preview);
            watchSelectedSource();
            refresh();
        }
        m_catalog.finishTransfer(result.error, 13);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(), photo] {
        Q_UNUSED(catalogLock);
        // Verify again: the file may have changed since the offline check.
        QFileInfo source(photo.path);
        source.stat();
        const QImage image = readPhoto(photo.path);
        if (image.isNull() || image.size() != photo.size)
            return Accepted{tr("The changed file could not be read or no longer matches this photo's size."), {}};
        const auto fingerprint = fingerprintFile(source, [] { return false; });
        if (fingerprint.digest.isEmpty() || !sameFileVersion(source, QFileInfo(photo.path)))
            return Accepted{tr("The replacement could not be read or changed during verification."), {}};
        saveVerifiedOriginal(catalog, photo.id, fingerprint, image);
        if (readOfflinePreview(catalog, photo.id).fingerprint != fingerprint.digest)
            return Accepted{tr("The changed file could not be recorded. Try again."), {}};
        return Accepted{{}, resizedPreview(image, previewBounds)};
    }));
}

void Backend::chooseReplacement() {
    if (!m_picker || !sourceMissing() || !canBackupCatalog())
        return;
    m_relinkSelection = m_library.selectedPhoto().id;
    m_picker->openReplacementPhoto();
}

void Backend::relinkOriginal(const QUrl &url) {
    if (!sourceMissing() || !canBackupCatalog() || !url.isLocalFile())
        return;
    const auto photo = m_library.selectedPhoto();
    QFileInfo source(url.toLocalFile());
    const QString target = source.canonicalFilePath();
    if (target == photo.path) {
        retrySource();
        return;
    }
    const auto targetKey = importPathKey(target);
    if (target.isEmpty() || std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const Photo &other) {
            return importPathKey(other.path) == targetKey;
        })) {
        m_catalog.setTransferError(tr("Choose an available file that isn’t already in the catalog."));
        return;
    }

    m_catalog.beginTransfer();
    struct Relink {
        QString error;
        QImage preview;
    };
    auto *watcher = new QFutureWatcher<Relink>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, target] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.error.isEmpty()) {
            auto &photo = m_library.selectedPhoto();
            m_thumbnails.remove(photo.path);
            photo.path = target;
            photo.missing = false;
            photo.changed = false;
            m_originalPreview = result.preview;
            m_collections.refreshAlbumFilter();
            m_library.rebuildModel();
            m_collections.refreshStacks();
            watchSelectedSource();
            refresh();
        }
        m_catalog.finishTransfer(result.error, 10);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(),
                                         photo, target] {
        Q_UNUSED(catalogLock);
        const auto expected = readOfflinePreview(catalog, photo.id);
        if (expected.fingerprint.isEmpty())
            return Relink{tr("This original has no cached fingerprint. Restore it to its saved location."), {}};
        QFileInfo source(target);
        source.stat();
        // A match records the new file's stamp, so it opens without another hash once relinked.
        if (!sourceMatches(catalog, photo.id, expected, source))
            return Relink{tr("This file does not match the original."), {}};
        const QImage image = readPhoto(target);
        if (image.size() != photo.size || !sameFileVersion(source, QFileInfo(target)))
            return Relink{tr("The replacement could not be read or changed during verification."), {}};
        return Relink{relinkCatalogPhoto(catalog, photo.id, photo.path, target),
                      resizedPreview(image, previewBounds)};
    }));
}

void Backend::queueCurrentEdit() {
    if (!m_catalog.locked() || m_library.selected() < 0)
        return;
    const auto &photo = m_library.selectedPhoto();
    m_catalog.enqueue({photo.id, photo.path, photo.size, photo.edits(), "", photo.culling});
    m_catalog.queueSave();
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

QSize Backend::dimensions() const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    return photo.edits().crop.isEmpty() ? rotatedSize(photo.size, photo.edits().rotation) : photo.edits().crop.size();
}

QRectF Backend::cropRect() const {
    const QRectF full(0, 0, 1, 1);
    if (m_library.selected() < 0 || m_library.selectedPhoto().edits().crop.isEmpty())
        return full;
    const auto &photo = m_library.selectedPhoto();
    const auto size = rotatedSize(photo.size, photo.edits().rotation);
    const auto rect = photo.edits().crop;
    return {double(rect.x()) / size.width(), double(rect.y()) / size.height(),
            double(rect.width()) / size.width(), double(rect.height()) / size.height()};
}

QVariantList Backend::values() const {
    QVariantList list;
    const Adjustments edits = m_library.selected() < 0 ? Adjustments{} : m_library.selectedPhoto().edits();
    for (int value : edits.values)
        list.append(value);
    return list;
}

bool Backend::canUndo() const {
    return sourceReady() && m_library.selectedPhoto().step > 0;
}

bool Backend::canRedo() const {
    return sourceReady() && m_library.selectedPhoto().step + 1 < m_library.selectedPhoto().history.size();
}

bool Backend::dirty() const {
    return std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [](const Photo &photo) {
        return !(photo.edits() == photo.exported);
    });
}

QImage Backend::thumbnail(int index) const {
    if (index < 0 || index >= m_library.count())
        return {};
    return m_thumbnails.image(m_library.photo(index).path);
}

QUrl Backend::suggestedExport() const {
    if (m_library.selected() < 0)
        return {};
    const QFileInfo info(m_library.selectedPhoto().path);
    return QUrl::fromLocalFile(info.absolutePath() + '/' + info.completeBaseName() + "-edited.jpg");
}

void Backend::importPhotos(const QList<QUrl> &urls) {
    m_import.importPhotos(urls);
}

void Backend::importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix) {
    m_import.importCopies(urls, destination, prefix);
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

void Backend::exportPhoto(const QUrl &url) {
    if (m_catalog.busy() || !sourceReady() || !url.isLocalFile())
        return;
    const QString path = url.toLocalFile();
    if (std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const Photo &p) {
            return sameFile(p.path, path);
        })) {
        emit statusChanged(3);
        return;
    }
    m_catalog.setBusy(true);
    const int index = m_library.selected();
    const QString source = m_library.photo(index).path;
    const Adjustments edits = m_library.photo(index).edits();
    auto *watcher = new QFutureWatcher<bool>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, index, edits] {
        const bool success = watcher->result();
        watcher->deleteLater();
        if (success)
            m_library.photo(index).exported = edits;
        emit statusChanged(success ? 4 : 5);
        m_catalog.setBusy(false);
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run([source, path, edits, expectedSize = m_library.photo(index).size,
                                         id = m_library.photo(index).id, catalog = m_catalog.path()] {
        QFileInfo sourceInfo(source);
        sourceInfo.stat();
        if (!sourceMatches(catalog, id, readOfflinePreview(catalog, id), sourceInfo))
            return false;
        const QImage image = readPhoto(source);
        if (image.size() != expectedSize || !sameFileVersion(sourceInfo, QFileInfo(source)))
            return false;
        return writePhoto(developPhoto(image, edits), path);
    }));
}

void Backend::setComparePaths(const QStringList &paths) {
    const QStringList pair = paths.size() == 2 && paths[0] != paths[1] &&
        m_library.rowForPath(paths[0]) >= 0 && m_library.rowForPath(paths[1]) >= 0
        ? paths : QStringList{};
    if (pair == m_comparePaths)
        return;
    m_comparePaths = pair;
    ++m_compareGeneration;
    m_compareLoading = !m_comparePaths.isEmpty();
    m_comparePreviews.clear();
    emit compareChanged();
    loadCompare();
}

QImage Backend::comparePreview(int slot) const {
    return m_comparePreviews.value(slot);
}

void Backend::loadCompare() {
    if (m_compareWorkerActive || m_comparePaths.isEmpty())
        return;

    struct Source {
        QString path;
        QString id;
        QSize size;
        Adjustments edits;
    };
    QList<Source> photos;
    for (const auto &path : std::as_const(m_comparePaths)) {
        const int row = m_library.rowForPath(path);
        if (row < 0) {
            setComparePaths({});
            return;
        }
        const auto &photo = m_library.photo(row);
        photos.append({photo.path, photo.id, photo.size, photo.edits()});
    }

    m_compareWorkerActive = true;
    auto *watcher = new QFutureWatcher<QList<QImage>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation = m_compareGeneration] {
        m_compareWorkerActive = false;
        if (generation == m_compareGeneration) {
            m_comparePreviews = watcher->result();
            m_compareLoading = false;
            emit compareChanged();
        } else {
            loadCompare();
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run([photos, catalog = m_catalog.path()] {
        QList<QImage> previews;
        for (const auto &photo : photos) {
            QFileInfo source(photo.path);
            source.stat();
            const auto cached = readOfflinePreview(catalog, photo.id);
            const QImage image = readPhoto(photo.path);
            const bool matches = sourceMatches(catalog, photo.id, cached, source);
            const QImage preview = image.size() == photo.size && matches &&
                sameFileVersion(source, QFileInfo(photo.path))
                ? resizedPreview(image, previewBounds) : cached.image;
            const auto developed = developBasePhoto(preview, photo.edits);
            previews.append(applyEffects(cropPhoto(developed, photo.edits.crop,
                                                   rotatedSize(photo.size, photo.edits.rotation)), photo.edits));
        }
        return previews;
    }));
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

bool Backend::canCreateStack(const QStringList &paths) const {
    return m_collections.canCreateStack(paths);
}

QString Backend::createStack(const QStringList &paths) {
    return m_collections.createStack(paths);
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
    finishAdjustment();
    ++m_sourceGeneration;
    m_library.setSelected(index);
    m_library.photo(index).missing = false;
    watchSelectedSource();
    m_originalPreview = std::move(original);
    const auto &path = m_library.photo(index).path;
    if (sourceReady())
        m_thumbnails.offer(path, m_originalPreview);
    refresh();
    m_catalog.queueSave();
    loadSelectedPreview();
}

void Backend::setDetailZoom(bool enabled, bool original) {
    const DetailMode mode = !enabled ? Fit : original ? OriginalPixels : EditedPixels;
    if (mode == m_detailMode)
        return;
    m_detailMode = mode;
    updateDetail();
}

void Backend::updateDetail() {
    ++m_detailGeneration;
    m_detailImage = {};
    m_detailFailed = false;
    emit detailChanged();
    loadDetail();
}

void Backend::loadDetail() {
    if (m_loadingDetail || m_detailMode == Fit || !sourceReady())
        return;

    m_loadingDetail = true;
    const auto &photo = m_library.selectedPhoto();
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation = m_detailGeneration] {
        m_loadingDetail = false;
        if (generation == m_detailGeneration) {
            m_detailImage = watcher->result();
            m_detailFailed = m_detailImage.isNull();
            emit detailChanged();
        } else {
            // Changes made during rendering require only the latest image.
            loadDetail();
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, size = photo.size,
                                         edits = photo.edits(), mode = m_detailMode,
                                         id = photo.id, catalog = m_catalog.path()] {
        QFileInfo info(path);
        info.stat();
        if (!sourceMatches(catalog, id, readOfflinePreview(catalog, id), info))
            return QImage{};
        const QImage source = readPhoto(path);
        if (source.size() != size || !sameFileVersion(info, QFileInfo(path)))
            return QImage{};
        return mode == OriginalPixels ? source : developPhoto(source, edits);
    }));
}

void Backend::refresh(bool rebuildBase) {
    updateDetail();
    if (m_library.selected() < 0) {
        m_fullPreview = {};
        m_preview = {};
        m_histogram.clear();
        ++m_revision;
        emit changed();
        return;
    }
    const auto &photo = m_library.selectedPhoto();
    const auto &edits = photo.edits();
    if (rebuildBase)
        m_fullPreview = developBasePhoto(m_originalPreview, edits);
    m_preview = applyEffects(cropPhoto(m_fullPreview, edits.crop, rotatedSize(photo.size, edits.rotation)), edits);
    std::array<int, 64> bins{};
    for (int y = 0; y < m_preview.height(); y += 3) {
        const auto *line = reinterpret_cast<const QRgb *>(m_preview.constScanLine(y));
        for (int x = 0; x < m_preview.width(); x += 3)
            ++bins[qGray(line[x]) / 4];
    }
    const int peak = *std::max_element(bins.begin(), bins.end());
    m_histogram.clear();
    for (int bin : bins)
        m_histogram.append(peak ? double(bin) / peak : 0.0);
    ++m_revision;
    emit changed();
}

void Backend::push(const Adjustments &edits, bool rebuildBase) {
    auto &photo = m_library.selectedPhoto();
    if (photo.edits() == edits)
        return;
    photo.history.resize(photo.step + 1);
    photo.history.append(edits);
    ++photo.step;
    refresh(rebuildBase);
    if (m_activeControl < 0)
        queueCurrentEdit();
}

QStringList Backend::controlLabels() const {
    QStringList labels;
    for (const auto &row : adjustmentTable)
        labels << QString::fromUtf8(row.label);
    return labels;
}

int Backend::controlMinimum(int control) const {
    return control >= 0 && control < Adjustments::Count ? adjustmentTable[control].minimum : 0;
}

int Backend::controlMaximum(int control) const {
    return control >= 0 && control < Adjustments::Count ? adjustmentTable[control].maximum : 0;
}

void Backend::adjust(int control, int value) {
    if (m_catalog.transfer() || !sourceReady() || control < 0 || control >= Adjustments::Count)
        return;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto kind = static_cast<Adjustments::Control>(control);
    value = std::clamp(value, Adjustments::minimum(kind), Adjustments::maximum(kind));
    if (edits.values[control] == value)
        return;
    if (m_activeControl != control)
        finishAdjustment();
    edits.values[control] = value;
    const bool rebuildBase = adjustmentTable[kind].group == AdjustmentGroup::Develop;
    if (m_activeControl == control) {
        photo.history[photo.step] = edits;
        refresh(rebuildBase);
    } else {
        m_activeControl = control;
        emit catalogAvailabilityChanged();
        push(edits, rebuildBase);
    }
}

void Backend::finishAdjustment() {
    if (m_activeControl < 0)
        return;
    m_activeControl = -1;
    queueCurrentEdit();
    emit catalogAvailabilityChanged();
}

void Backend::undo() {
    finishAdjustment();
    if (!m_catalog.transfer() && canUndo()) {
        --m_library.selectedPhoto().step;
        refresh();
        queueCurrentEdit();
    }
}

void Backend::redo() {
    finishAdjustment();
    if (!m_catalog.transfer() && canRedo()) {
        ++m_library.selectedPhoto().step;
        refresh();
        queueCurrentEdit();
    }
}

void Backend::reset() {
    finishAdjustment();
    if (!m_catalog.transfer() && sourceReady())
        push({});
}

void Backend::rotate(bool clockwise) {
    finishAdjustment();
    if (m_catalog.transfer() || !sourceReady())
        return;
    const auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const QRect crop = edits.crop;
    if (!crop.isEmpty()) {
        edits.crop = clockwise
            ? QRect(size.height() - crop.y() - crop.height(), crop.x(), crop.height(), crop.width())
            : QRect(crop.y(), size.width() - crop.x() - crop.width(), crop.height(), crop.width());
    }
    edits.rotation = (edits.rotation + (clockwise ? 1 : 3)) % 4;
    push(edits);
}

void Backend::applyCrop(const QRectF &rect) {
    if (m_catalog.transfer() || !sourceReady() || !qIsFinite(rect.left()) || !qIsFinite(rect.top()) ||
        !qIsFinite(rect.right()) || !qIsFinite(rect.bottom()))
        return;
    const auto bounded = rect.intersected(QRectF(0, 0, 1, 1));
    if (bounded.isEmpty())
        return;

    finishAdjustment();
    const auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const int x = std::min(size.width() - 1, qRound(bounded.left() * size.width()));
    const int y = std::min(size.height() - 1, qRound(bounded.top() * size.height()));
    const int right = qRound(bounded.right() * size.width());
    const int bottom = qRound(bounded.bottom() * size.height());
    const QRect crop(x, y, std::max(1, right - x), std::max(1, bottom - y));
    edits.crop = crop.size() == size ? QRect() : crop;
    push(edits);
}

void Backend::setPicker(FilePicker *picker) {
    m_picker = picker;
    m_import.setPicker(picker);
    connect(picker, &FilePicker::openSelected, this, &Backend::importSelectionReady);
    connect(picker, &FilePicker::replacementPhotoSelected, this, [this](const QUrl &url) {
        if (m_library.selected() >= 0 && m_library.selectedId() == std::exchange(m_relinkSelection, {}))
            relinkOriginal(url);
    });
    connect(picker, &FilePicker::exportSelected, this, [this](const QUrl &url) {
        if (m_library.selected() == m_exportSelection)
            exportPhoto(url);
        else
            emit statusChanged(6);
    });
    connect(picker, &FilePicker::catalogBackupDestinationSelected, this, &Backend::createCatalogBackup);
    connect(picker, &FilePicker::catalogBackupSourceSelected, this, &Backend::catalogRestoreSelected);
    connect(picker, &FilePicker::failed, this, &Backend::pickerFailed);
}

void Backend::openPicker() {
    if (m_picker && !m_catalog.busy() && m_catalog.loadError().isEmpty())
        m_picker->openPhotos();
}

void Backend::exportCurrent() {
    if (m_picker && !m_catalog.busy() && sourceReady()) {
        m_exportSelection = m_library.selected();
        m_picker->exportPhoto(suggestedExport());
    }
}
