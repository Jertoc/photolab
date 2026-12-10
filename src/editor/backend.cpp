#include "backend.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoopLocker>
#include <QFutureWatcher>
#include <QImageReader>
#include "photolistmodel.h"  // Full definition needed for PhotoListModel member
#include <QLockFile>
#include <QPromise>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "filepicker.h"
#include "importcopy.h"
#include "offlinepreview.h"

namespace {
const QSize previewBounds(1280, 1280);
const QSize thumbnailBounds(136, 88);

QByteArray importFingerprint(const QFileInfo &info, const std::function<bool()> &cancelled) {
    QFile file(info.filePath());
    if (!file.open(QIODevice::ReadOnly) || file.size() != info.size())
        return {};
    const auto hash = hashImportFile(file, cancelled);
    return sameFileVersion(info, QFileInfo(file.fileName())) ? hash : QByteArray{};
}

QImage resizedPreview(const QImage &image, const QSize &bounds) {
    if (image.width() <= bounds.width() && image.height() <= bounds.height())
        return image;
    return image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}
void cacheOriginal(const QString &catalog, const QString &id, const QFileInfo &source, const QImage &image) {
    if (catalog.isEmpty() || id.isEmpty() || !sameFileVersion(source, QFileInfo(source.filePath())))
        return;
    const auto digest = importFingerprint(source, [] { return false; });
    if (!digest.isEmpty())
        saveOfflinePreview(catalog, id, {digest, resizedPreview(image, QSize(512, 512))});
}

}

Backend::Backend(QObject *parent, qsizetype thumbnailCacheKiB)
    : QObject(parent), m_thumbnails(thumbnailCacheKiB), m_photoModel(new PhotoListModel(this)),
      m_libraryModel(*m_photoModel) {
    connect(&m_sourceWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
        if (m_selected < 0 || m_catalogTransfer || m_photos[m_selected].path != path)
            return;
        ++m_sourceGeneration;
        m_originalPreview = {};
        m_photos[m_selected].missing = false;
        m_thumbnails.remove(path);
        refresh();
        loadSelectedPreview();
    });
}

bool Backend::sourceReady() const {
    return m_selected >= 0 && !m_photos[m_selected].missing && !m_originalPreview.isNull();
}

bool Backend::sourceMissing() const {
    return m_selected >= 0 && m_photos[m_selected].missing;
}

bool Backend::sourceChanged() const {
    return sourceMissing() && m_photos[m_selected].changed;
}

void Backend::openCatalog(const QString &path, const QList<QUrl> &initialPhotos) {
    if (path.isEmpty() || catalogEnabled())
        return;
    m_catalogPath = path;
    setBusy(true);
    emit catalogChanged();
    auto *watcher = new QFutureWatcher<CatalogContents>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, initialPhotos] {
        const auto catalog = watcher->result();
        watcher->deleteLater();
        m_catalogLock = catalog.lock;
        m_catalogLoadError = catalog.error;
        emit catalogChanged();
        if (!m_catalogLoadError.isEmpty()) {
            setBusy(false);
            return;
        }
        applyCatalog(catalog);
        setBusy(false);
        if (!initialPhotos.isEmpty())
            importPhotos(initialPhotos);
    });
    watcher->setFuture(QtConcurrent::run([path] { return loadCatalog(path); }));
}

void Backend::applyCatalog(const CatalogContents &catalog) {
    // In-flight workers retain their slots until completion but their old results are discarded.
    ++m_catalogGeneration;
    setComparePaths({});
    m_thumbnails.clear();
    m_thumbnailDemand.clear();
    m_thumbnailQueue.clear();
    m_originalPreview = {};
    m_exportSelection = -1;
    m_relinkSelection.clear();
    m_selected = -1;
    m_activeControl = -1;
    m_photos.clear();
    const auto *previousCollection = findAlbum(m_activeAlbum);
    if (previousCollection && previousCollection->kind == CatalogAlbum::Smart)
        m_libraryModel.setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder);
    m_albums = catalog.albums;
    m_expandedStacks.clear();
    m_activeAlbum.clear();
    m_albumsDirty = false;
    refreshAlbumFilter();

    QStringList paths;
    QList<Culling> culling;
    for (const auto &record : catalog.photos) {
        Photo photo;
        photo.path = record.path;
        photo.id = record.id;
        photo.size = record.size;
        photo.culling = record.culling;
        photo.history = {record.edits};
        if (record.id == catalog.selection)
            m_selected = m_photos.size();
        paths.append(photo.path);
        culling.append(photo.culling);
        m_photos.append(std::move(photo));
    }
    if (!m_photos.isEmpty() && m_selected < 0)
        m_selected = 0;
    
    m_photoModel->replace(paths, culling);
    refreshStacks();
    emit albumsChanged();
    emit photoCullingChanged(-1);
    watchSelectedSource();
    refresh();
    loadSelectedPreview();
}

bool Backend::canRestoreCatalog() const {
    return m_catalogLock && !m_busy && !m_catalogSaving && !m_saveRequested && m_activeControl < 0;
}

bool Backend::canBackupCatalog() const {
    return canRestoreCatalog() && m_catalogLoadError.isEmpty();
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

void Backend::beginCatalogTransfer() {
    m_catalogTransfer = true;
    m_catalogTransferError.clear();
    setBusy(true);
    emit catalogChanged();
}

void Backend::finishCatalogTransfer(const QString &error, int successStatus) {
    m_catalogTransferError = error;
    m_catalogTransfer = false;
    setBusy(false);
    emit catalogChanged();
    if (error.isEmpty())
        emit statusChanged(successStatus);
    loadSelectedPreview();
    loadNextThumbnail();
}

void Backend::createCatalogBackup(const QUrl &url) {
    if (!canBackupCatalog() || !url.isLocalFile())
        return;
    const QString destination = url.toLocalFile();
    if (std::any_of(m_photos.cbegin(), m_photos.cend(), [&](const Photo &photo) {
            return sameFile(photo.path, destination);
        })) {
        emit statusChanged(3);
        return;
    }
    const QString suffix = QFileInfo(destination).suffix().toLower();
    if (suffix != "sqlite3" && suffix != "sqlite") {
        m_catalogTransferError = tr("Choose a .sqlite3 or .sqlite file for the catalog backup.");
        emit catalogChanged();
        return;
    }
    beginCatalogTransfer();
    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock] {
        const QString error = watcher->result();
        watcher->deleteLater();
        finishCatalogTransfer(error, 7);
    });
    watcher->setFuture(QtConcurrent::run([path = m_catalogPath, destination, catalogLock = m_catalogLock] {
        Q_UNUSED(catalogLock);
        return backupCatalog(path, destination);
    }));
}

void Backend::restoreCatalogBackup(const QUrl &url) {
    if (!canRestoreCatalog() || !url.isLocalFile())
        return;
    beginCatalogTransfer();
    auto *watcher = new QFutureWatcher<CatalogRestore>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.error.isEmpty()) {
            m_catalogLoadError.clear();
            m_catalogRecoveryPath = result.recoveryPath;
            applyCatalog(result.catalog);
            emit catalogRestored();
        }
        finishCatalogTransfer(result.error, 8);
    });
    watcher->setFuture(QtConcurrent::run([path = m_catalogPath, source = url.toLocalFile(),
                                        readable = m_catalogLoadError.isEmpty(), catalogLock = m_catalogLock] {
        Q_UNUSED(catalogLock);
        return restoreCatalog(path, source, readable);
    }));
}

void Backend::watchSelectedSource() {
    const QString path = m_selected >= 0 ? m_photos[m_selected].path : QString{};
    const auto watched = m_sourceWatcher.files();
    if (watched.contains(path))
        return;
    if (!watched.isEmpty())
        m_sourceWatcher.removePaths(watched);
    if (QFileInfo(path).isFile())
        m_sourceWatcher.addPath(path);
}

void Backend::loadSelectedPreview() {
    if (m_loadingPreview || m_catalogTransfer || !m_catalogLoadError.isEmpty() ||
        m_selected < 0 || sourceReady() || sourceMissing())
        return;

    m_loadingPreview = true;
    const auto &photo = m_photos[m_selected];
    struct Preview {
        QImage image;
        bool missing = false;
        bool changed = false;
    };
    auto *watcher = new QFutureWatcher<Preview>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, index = m_selected, generation = m_catalogGeneration,
             sourceGeneration = m_sourceGeneration, path = photo.path] {
        const auto preview = watcher->result();
        watcher->deleteLater();
        m_loadingPreview = false;
        if (generation == m_catalogGeneration && sourceGeneration == m_sourceGeneration &&
            index == m_selected && m_photos[index].path == path) {
            m_photos[index].missing = preview.missing;
            m_photos[index].changed = preview.changed;
            m_originalPreview = preview.image;
            watchSelectedSource();
            if (!preview.image.isNull() && m_thumbnailDemand.contains(path) && !m_thumbnails.contains(path))
                cacheThumbnail(path, resizedPreview(preview.image, thumbnailBounds));
            refresh();
        }
        loadSelectedPreview();
        loadNextThumbnail();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, expectedSize = photo.size,
                                         id = photo.id, catalog = m_catalogPath] {
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path);
        const auto cached = readOfflinePreview(catalog, id);
        const bool matches = cached.fingerprint.isEmpty() ||
                             cached.fingerprint == importFingerprint(source, [] { return false; });
        if (image.size() == expectedSize && matches && sameFileVersion(source, QFileInfo(path))) {
            if (cached.image.isNull()) {
                cacheOriginal(catalog, id, source, image);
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
    if (m_photoModel->rowForPath(path) < 0)
        return;
    ++m_thumbnailDemand[path];
    if (m_thumbnails.contains(path))
        return;
    if ((sourceReady() || offlinePreviewReady()) && m_photos[m_selected].path == path) {
        cacheThumbnail(path, resizedPreview(m_originalPreview, thumbnailBounds));
        return;
    }
    if ((m_loadingThumbnail != path || m_thumbnailGeneration != m_catalogGeneration) &&
        !m_thumbnailQueue.contains(path))
        m_thumbnailQueue.append(path);
    loadNextThumbnail();
}

void Backend::releaseThumbnail(const QString &path) {
    auto demand = m_thumbnailDemand.find(path);
    if (demand == m_thumbnailDemand.end())
        return;
    if (--demand.value() == 0) {
        m_thumbnailDemand.erase(demand);
        m_thumbnailQueue.removeAll(path);
    }
}

void Backend::cacheThumbnail(const QString &path, QImage image) {
    if (image.isNull())
        return;
    const qsizetype kibibytes = (image.sizeInBytes() + 1023) / 1024;
    if (m_thumbnails.insert(path, new QImage(std::move(image)), kibibytes)) {
        m_thumbnailQueue.removeAll(path);
        emit thumbnailChanged(path);
    }
}

void Backend::loadNextThumbnail() {
    if (m_catalogTransfer || m_loadingPreview || !m_loadingThumbnail.isEmpty() || m_thumbnailQueue.isEmpty())
        return;

    const QString path = m_thumbnailQueue.takeFirst();
    const int row = m_photoModel->rowForPath(path);
    if (row < 0)
        return;
    m_loadingThumbnail = path;
    m_thumbnailGeneration = m_catalogGeneration;
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path, generation = m_catalogGeneration] {
        const QImage image = watcher->result();
        watcher->deleteLater();
        m_loadingThumbnail.clear();
        if (generation == m_catalogGeneration && m_thumbnailDemand.contains(path) && !m_thumbnails.contains(path))
            cacheThumbnail(path, image);
        loadNextThumbnail();
    });
    watcher->setFuture(QtConcurrent::run([path, expectedSize = m_photos[row].size,
                                         id = m_photos[row].id, catalog = m_catalogPath] {
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path);
        const auto cached = readOfflinePreview(catalog, id);
        const bool matches = cached.fingerprint.isEmpty() ||
                             cached.fingerprint == importFingerprint(source, [] { return false; });
        if (image.size() == expectedSize && matches && sameFileVersion(source, QFileInfo(path)))
            return resizedPreview(image, thumbnailBounds);
        return resizedPreview(cached.image, thumbnailBounds);
    }));
}

void Backend::retrySource() {
    if (m_catalogTransfer || !sourceMissing())
        return;
    m_thumbnails.remove(m_photos[m_selected].path);
    m_originalPreview = {};
    m_photos[m_selected].missing = false;
    m_photos[m_selected].changed = false;
    refresh();
    loadSelectedPreview();
}

void Backend::acceptChangedSource() {
    if (!sourceChanged() || !canBackupCatalog())
        return;
    beginCatalogTransfer();
    struct Accepted {
        QString error;
        QImage preview;
    };
    auto *watcher = new QFutureWatcher<Accepted>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    const auto photo = m_photos[m_selected];
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, id = photo.id] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.error.isEmpty() && m_selected >= 0 && m_photos[m_selected].id == id) {
            auto &selected = m_photos[m_selected];
            m_thumbnails.remove(selected.path);
            selected.missing = false;
            selected.changed = false;
            m_originalPreview = result.preview;
            // Replace a thumbnail already on screen with the accepted file's.
            if (m_thumbnailDemand.contains(selected.path))
                cacheThumbnail(selected.path, resizedPreview(result.preview, thumbnailBounds));
            watchSelectedSource();
            refresh();
        }
        finishCatalogTransfer(result.error, 13);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalogPath, catalogLock = m_catalogLock, photo] {
        Q_UNUSED(catalogLock);
        // Verify again: the file may have changed since the offline check.
        QFileInfo source(photo.path);
        source.stat();
        const QImage image = readPhoto(photo.path);
        if (image.isNull() || image.size() != photo.size)
            return Accepted{tr("The changed file could not be read or no longer matches this photo's size."), {}};
        const auto digest = importFingerprint(source, [] { return false; });
        if (digest.isEmpty() || !sameFileVersion(source, QFileInfo(photo.path)))
            return Accepted{tr("The replacement could not be read or changed during verification."), {}};
        saveOfflinePreview(catalog, photo.id, {digest, resizedPreview(image, QSize(512, 512))});
        if (readOfflinePreview(catalog, photo.id).fingerprint != digest)
            return Accepted{tr("The changed file could not be recorded. Try again."), {}};
        return Accepted{{}, resizedPreview(image, previewBounds)};
    }));
}

void Backend::chooseReplacement() {
    if (!m_picker || !sourceMissing() || !canBackupCatalog())
        return;
    m_relinkSelection = m_photos[m_selected].id;
    m_picker->openReplacementPhoto();
}

void Backend::relinkOriginal(const QUrl &url) {
    if (!sourceMissing() || !canBackupCatalog() || !url.isLocalFile())
        return;
    const auto photo = m_photos[m_selected];
    QFileInfo source(url.toLocalFile());
    const QString target = source.canonicalFilePath();
    if (target == photo.path) {
        retrySource();
        return;
    }
    const auto targetKey = importPathKey(target);
    if (target.isEmpty() || std::any_of(m_photos.cbegin(), m_photos.cend(), [&](const Photo &other) {
            return importPathKey(other.path) == targetKey;
        })) {
        m_catalogTransferError = tr("Choose an available file that isn’t already in the catalog.");
        emit catalogChanged();
        return;
    }

    beginCatalogTransfer();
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
            auto &photo = m_photos[m_selected];
            m_thumbnails.remove(photo.path);
            photo.path = target;
            photo.missing = false;
            photo.changed = false;
            m_originalPreview = result.preview;
            QStringList paths;
            QList<Culling> culling;
            for (const auto &entry : std::as_const(m_photos)) {
                paths.append(entry.path);
                culling.append(entry.culling);
            }
            refreshAlbumFilter();
            m_photoModel->replace(paths, culling);
            refreshStacks();
            watchSelectedSource();
            refresh();
        }
        finishCatalogTransfer(result.error, 10);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalogPath, catalogLock = m_catalogLock,
                                         photo, target] {
        Q_UNUSED(catalogLock);
        const auto expected = readOfflinePreview(catalog, photo.id);
        if (expected.fingerprint.isEmpty())
            return Relink{tr("This original has no cached fingerprint. Restore it to its saved location."), {}};
        QFileInfo source(target);
        source.stat();
        const auto digest = importFingerprint(source, [] { return false; });
        if (expected.fingerprint != digest)
            return Relink{tr("This file does not match the original."), {}};
        const QImage image = readPhoto(target);
        if (image.size() != photo.size || !sameFileVersion(source, QFileInfo(target)))
            return Relink{tr("The replacement could not be read or changed during verification."), {}};
        return Relink{relinkCatalogPhoto(catalog, photo.id, photo.path, target),
                      resizedPreview(image, previewBounds)};
    }));
}

void Backend::queueCurrentEdit() {
    if (!m_catalogLock || m_selected < 0)
        return;
    const auto &photo = m_photos[m_selected];
    m_pendingChanges.append({photo.id, photo.path, photo.size, photo.edits(), "", photo.culling});
    queueCatalogSave();
}

bool Backend::catalogWritable() const {
    // A catalog that failed to load stays locked for restore, but must never be written.
    return m_catalogLock && !m_catalogTransfer && m_catalogLoadError.isEmpty();
}

void Backend::queueCatalogSave() {
    if (!m_catalogLock || !m_catalogLoadError.isEmpty())
        return;
    m_saveRequested = true;
    startCatalogSave();
}

void Backend::startCatalogSave() {
    if (m_catalogSaving || !m_saveRequested || !m_catalogSaveError.isEmpty())
        return;
    m_catalogSaving = true;
    m_saveRequested = false;
    emit catalogAvailabilityChanged();
    const QList<CatalogPhoto> changes = std::exchange(m_pendingChanges, {});
    const auto albums = std::exchange(m_albumsDirty, false)
        ? std::optional{m_albums} : std::nullopt;
    const QString selection = m_selected >= 0 ? m_photos[m_selected].id : QString();
    emit catalogChanged();

    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, changes, savedAlbums = albums.has_value()] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (!error.isEmpty()) {
            m_pendingChanges = changes + m_pendingChanges;
            m_albumsDirty |= savedAlbums;
            m_saveRequested = true;
            m_catalogSaveError = error;
        }
        m_catalogSaving = false;
        if (m_saveRequested && m_catalogSaveError.isEmpty())
            startCatalogSave();
        else {
            emit catalogChanged();
            emit catalogAvailabilityChanged();
        }
    });
    watcher->setFuture(QtConcurrent::run([path = m_catalogPath, changes, selection, albums, catalogLock = m_catalogLock] {
        // Keep the process lock until the worker has closed its database connection.
        Q_UNUSED(catalogLock);
        return saveCatalog(path, changes, selection, albums);
    }));
}

void Backend::retryCatalogSave() {
    if (m_catalogSaveError.isEmpty())
        return;
    m_catalogSaveError.clear();
    startCatalogSave();
}

QVariantList Backend::photos() const {
    QVariantList list;
    for (const auto &photo : m_photos)
        list.append(QFileInfo(photo.path).fileName());
    return list;
}

QString Backend::name() const {
    return m_selected < 0 ? QString() : QFileInfo(m_photos[m_selected].path).fileName();
}

QSize Backend::dimensions() const {
    if (m_selected < 0)
        return {};
    const auto &photo = m_photos[m_selected];
    return photo.edits().crop.isEmpty() ? rotatedSize(photo.size, photo.edits().rotation) : photo.edits().crop.size();
}

QRectF Backend::cropRect() const {
    const QRectF full(0, 0, 1, 1);
    if (m_selected < 0 || m_photos[m_selected].edits().crop.isEmpty())
        return full;
    const auto &photo = m_photos[m_selected];
    const auto size = rotatedSize(photo.size, photo.edits().rotation);
    const auto rect = photo.edits().crop;
    return {double(rect.x()) / size.width(), double(rect.y()) / size.height(),
            double(rect.width()) / size.width(), double(rect.height()) / size.height()};
}

QVariantList Backend::values() const {
    QVariantList list;
    const Adjustments edits = m_selected < 0 ? Adjustments{} : m_photos[m_selected].edits();
    for (int value : edits.values)
        list.append(value);
    return list;
}

bool Backend::canUndo() const {
    return sourceReady() && m_photos[m_selected].step > 0;
}

bool Backend::canRedo() const {
    return sourceReady() && m_photos[m_selected].step + 1 < m_photos[m_selected].history.size();
}

bool Backend::dirty() const {
    return std::any_of(m_photos.cbegin(), m_photos.cend(), [](const Photo &photo) {
        return !(photo.edits() == photo.exported);
    });
}

QImage Backend::thumbnail(int index) const {
    if (index < 0 || index >= m_photos.size())
        return {};
    const auto *image = m_thumbnails.object(m_photos[index].path);
    return image ? *image : QImage();
}

QUrl Backend::suggestedExport() const {
    if (m_selected < 0)
        return {};
    const QFileInfo info(m_photos[m_selected].path);
    return QUrl::fromLocalFile(info.absolutePath() + '/' + info.completeBaseName() + "-edited.jpg");
}

void Backend::setBusy(bool busy) {
    m_busy = busy;
    emit busyChanged();
    emit catalogAvailabilityChanged();
}

void Backend::importPhotos(const QList<QUrl> &urls) {
    startImport(urls, {});
}

void Backend::importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix) {
    if (m_busy || !m_catalogLoadError.isEmpty())
        return;
    const QFileInfo folder(destination);
    const QString path = folder.canonicalFilePath();
    if (destination.isEmpty() || path.isEmpty() || !folder.isDir() || !folder.isWritable()) {
        emit statusChanged(9);
        return;
    }
    if (prefix.contains('/') || prefix.contains(QChar(92)) || prefix.contains(QChar::Null)) {
        emit statusChanged(11);
        return;
    }
    startImport(urls, path, prefix);
}

void Backend::chooseImportFolder() {
    if (m_picker && !m_busy && m_catalogLoadError.isEmpty())
        m_picker->openImportFolder();
}

void Backend::scanImportFolder(const QUrl &url) {
    if (m_busy || !m_catalogLoadError.isEmpty() || !url.isLocalFile())
        return;
    const QFileInfo folder(url.toLocalFile());
    const QString root = folder.canonicalFilePath();
    if (!folder.isDir() || root.isEmpty() || !folder.isReadable()) {
        emit statusChanged(12);
        return;
    }
    setBusy(true);
    auto *watcher = new QFutureWatcher<QVariantList>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock] {
        const auto files = watcher->result();
        watcher->deleteLater();
        setBusy(false);
        if (files.isEmpty())
            emit statusChanged(1);
        else
            emit importFolderScanned(files);
    });
    watcher->setFuture(QtConcurrent::run([root] {
        QSet<QByteArray> extensions{"avif"};
        for (const auto &extension : rawPhotoExtensions())
            extensions.insert(extension.toLatin1());
        const auto formats = QImageReader::supportedImageFormats();
        for (const auto &format : formats)
            extensions.insert(format);
        QStringList paths;
        QDirIterator files(root, QDir::Files | QDir::Readable | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto path = files.next();
            if (extensions.contains(QFileInfo(path).suffix().toLower().toLatin1()))
                paths.append(path);
        }
        paths.sort(Qt::CaseInsensitive);
        QVariantList result;
        const QDir folder(root);
        for (const auto &path : std::as_const(paths))
            result.append(QVariantMap{{"url", QUrl::fromLocalFile(path)}, {"name", folder.relativeFilePath(path)}});
        return result;
    }));
}

void Backend::cancelCopyImport() {
    if (m_copyCancellation && !m_copyCancellation->exchange(true))
        emit copyImportChanged();
}

void Backend::startImport(const QList<QUrl> &urls, const QString &destination, const QString &prefix) {
    if (m_busy || !m_catalogLoadError.isEmpty())
        return;
    if (urls.isEmpty()) {
        emit statusChanged(1);
        return;
    }
    
    const bool copying = !destination.isEmpty();
    QStringList paths;
    QSet<QString> pendingPaths;
    int unavailable = 0;
    int knownPaths = 0;
    for (const auto &url : urls) {
        const auto path = url.isLocalFile() ? QFileInfo(url.toLocalFile()).canonicalFilePath() : QString{};
        if (path.isEmpty()) {
            ++unavailable;
        } else if (pendingPaths.contains(path) || m_photoModel->rowForPath(path) >= 0) {
            ++knownPaths;
        } else {
            paths.append(path);
            pendingPaths.insert(path);
        }
    }
    if (paths.isEmpty()) {
        emit statusChanged(copying ? 0 : 1);
        if (copying) {
            emit importDuplicatesSkipped(knownPaths);
            emit copyImportFinished(0, unavailable, false);
        }
        return;
    }

    struct ImportBatch {
        QList<Photo> photos;
        QImage firstPreview;
        bool selectFirst = false;
        int duplicates = 0;
        int failed = 0;
        bool cancelled = false;
    };

    QStringList existingPaths;
    existingPaths.reserve(m_photos.size());
    for (const auto &photo : std::as_const(m_photos))
        existingPaths.append(photo.path);

    setBusy(true);
    if (copying) {
        m_copyCancellation = std::make_shared<std::atomic_bool>(false);
        emit copyImportChanged();
    }
    const int firstRow = m_photos.size();
    auto *watcher = new QFutureWatcher<ImportBatch>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::resultReadyAt, this, [this, watcher](int result) {
        auto batch = watcher->resultAt(result);
        if (batch.photos.isEmpty())
            return;
        QStringList addedPaths;
        for (auto &photo : batch.photos) {
            addedPaths.append(photo.path);
            
            // Extract folder path from file path for library grid filtering
            QString folder = QFileInfo(photo.path).dir().absolutePath();
            
            if (m_catalogLock) {
                m_pendingChanges.append({photo.id, photo.path, photo.size, photo.edits(), folder, photo.culling});
            }
        }
        const int start = m_photos.size();
        m_photos.append(std::move(batch.photos));
        if (m_photoModel) {
            m_photoModel->append(addedPaths);
        }
        if (batch.selectFirst)
            activatePhoto(start, std::move(batch.firstPreview));
        else
            queueCatalogSave();
    });
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, lock, firstRow, copying, knownPaths] {
        const auto result = watcher->resultAt(watcher->future().resultCount() - 1);
        const int completed = m_photos.size() - firstRow;
        watcher->deleteLater();
        emit statusChanged(!copying && result.failed ? 2 : 0);
        emit importDuplicatesSkipped(result.duplicates + (copying ? knownPaths : 0));
        if (copying) {
            m_copyCancellation.reset();
            emit copyImportFinished(completed, result.failed, result.cancelled);
        }
        setBusy(false);
        if (copying)
            emit copyImportChanged();
    });
    watcher->setFuture(QtConcurrent::run([paths, existingPaths, destination, prefix, copying, unavailable,
                                          cancellation = m_copyCancellation,
                                          catalog = m_catalogLock ? m_catalogPath : QString{}](QPromise<ImportBatch> &promise) {
        const auto cancelled = [&] { return cancellation && cancellation->load(); };
        struct OriginalGroup {
            QList<QFileInfo> pending;
            QMultiHash<QByteArray, QFileInfo> fingerprints;
        };
        QHash<qint64, OriginalGroup> originalsBySize;
        for (const auto &path : existingPaths) {
            if (cancelled())
                break;
            QFileInfo info(path);
            info.stat();
            if (info.isFile())
                originalsBySize[info.size()].pending.append(info);
        }

        QSet<QString> reservedPathKeys;
        if (copying) {
            reservedPathKeys.reserve(existingPaths.size());
            for (const auto &path : existingPaths)
                reservedPathKeys.insert(importPathKey(path));
        }

        ImportBatch batch;
        bool first = true;
        int duplicates = 0;
        int failed = copying ? unavailable : 0;
        int cacheWrites = 0;
        for (const auto &path : paths) {
            if (cancelled())
                break;
            QFileInfo info(path);
            info.stat();
            const qint64 size = info.size();
            const QImage image = readPhoto(path);
            if (image.isNull()) {
                ++failed;
                continue;
            }

            auto &originals = originalsBySize[size];
            QByteArray fingerprint;
            if (!originals.pending.isEmpty() || !originals.fingerprints.isEmpty())
                fingerprint = importFingerprint(info, cancelled);
            if (!fingerprint.isEmpty()) {
                const auto matches = originals.fingerprints.values(fingerprint);
                bool duplicate = std::any_of(matches.cbegin(), matches.cend(), [](const QFileInfo &original) {
                    return sameFileVersion(original, QFileInfo(original.filePath()));
                });
                while (!duplicate && !originals.pending.isEmpty() && !cancelled()) {
                    const QFileInfo original = originals.pending.takeLast();
                    const auto originalFingerprint = importFingerprint(original, cancelled);
                    if (!originalFingerprint.isEmpty())
                        originals.fingerprints.insert(originalFingerprint, original);
                    duplicate = originalFingerprint == fingerprint;
                }
                // Reading same-size originals can take long enough for the candidate to change.
                if (!sameFileVersion(info, QFileInfo(path))) {
                    fingerprint.clear();
                } else if (duplicate) {
                    ++duplicates;
                    continue;
                }
            }
            if (cancelled())
                break;

            const QString accepted = copying ? copyImportFile(info, destination, reservedPathKeys, cancelled, prefix) : path;
            if (accepted.isEmpty()) {
                if (cancelled())
                    break;
                ++failed;
                continue;
            }
            if (copying)
                reservedPathKeys.insert(importPathKey(accepted));
            QFileInfo acceptedInfo = accepted == path ? info : QFileInfo(accepted);
            if (accepted != path)
                acceptedInfo.stat();
            if (fingerprint.isEmpty())
                originals.pending.append(acceptedInfo);
            else
                originals.fingerprints.insert(fingerprint, acceptedInfo);

            Photo photo;
            photo.path = accepted;
            photo.size = image.size();
            if (!catalog.isEmpty()) {
                photo.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!fingerprint.isEmpty() && sameFileVersion(acceptedInfo, QFileInfo(accepted)))
                    saveOfflinePreview(catalog, photo.id, {fingerprint, resizedPreview(image, QSize(512, 512))});
                else
                    cacheOriginal(catalog, photo.id, acceptedInfo, image);
                if (++cacheWrites % 32 == 0)
                    pruneOfflinePreviews(catalog);
            }
            batch.photos.append(std::move(photo));
            if (first) {
                batch.firstPreview = resizedPreview(image, previewBounds);
                batch.selectFirst = true;
                first = false;
            }
            // Publish the first result immediately, then add rows in small batches.
            if (batch.selectFirst || batch.photos.size() == 16) {
                promise.addResult(std::move(batch));
                batch = {};
            }
        }
        // Publish the final duplicate count even when the last photo batch was already sent.
        batch.duplicates = duplicates;
        batch.failed = failed;
        batch.cancelled = cancelled();
        pruneOfflinePreviews(catalog);
        promise.addResult(std::move(batch));
    }));
}

void Backend::exportPhoto(const QUrl &url) {
    if (m_busy || !sourceReady() || !url.isLocalFile())
        return;
    const QString path = url.toLocalFile();
    if (std::any_of(m_photos.cbegin(), m_photos.cend(), [&](const Photo &p) {
            return sameFile(p.path, path);
        })) {
        emit statusChanged(3);
        return;
    }
    setBusy(true);
    const int index = m_selected;
    const QString source = m_photos[index].path;
    const Adjustments edits = m_photos[index].edits();
    auto *watcher = new QFutureWatcher<bool>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, index, edits] {
        const bool success = watcher->result();
        watcher->deleteLater();
        if (success)
            m_photos[index].exported = edits;
        emit statusChanged(success ? 4 : 5);
        setBusy(false);
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run([source, path, edits, expectedSize = m_photos[index].size,
                                         id = m_photos[index].id, catalog = m_catalogPath] {
        QFileInfo sourceInfo(source);
        sourceInfo.stat();
        const auto expected = readOfflinePreview(catalog, id).fingerprint;
        if (!expected.isEmpty() && expected != importFingerprint(sourceInfo, [] { return false; }))
            return false;
        const QImage image = readPhoto(source);
        if (image.size() != expectedSize || !sameFileVersion(sourceInfo, QFileInfo(source)))
            return false;
        return writePhoto(developPhoto(image, edits), path);
    }));
}

void Backend::setComparePaths(const QStringList &paths) {
    const QStringList pair = paths.size() == 2 && paths[0] != paths[1] &&
        m_photoModel->rowForPath(paths[0]) >= 0 && m_photoModel->rowForPath(paths[1]) >= 0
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
        const int row = m_photoModel->rowForPath(path);
        if (row < 0) {
            setComparePaths({});
            return;
        }
        const auto &photo = m_photos[row];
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
    watcher->setFuture(QtConcurrent::run([photos, catalog = m_catalogPath] {
        QList<QImage> previews;
        for (const auto &photo : photos) {
            QFileInfo source(photo.path);
            source.stat();
            const auto cached = readOfflinePreview(catalog, photo.id);
            const QImage image = readPhoto(photo.path);
            const bool matches = cached.fingerprint.isEmpty() ||
                cached.fingerprint == importFingerprint(source, [] { return false; });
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
    QVariantList result;
    for (const auto &album : m_albums) {
        if (album.kind == CatalogAlbum::Stack)
            continue;
        const auto &filter = album.filter;
        result.append(QVariantMap{{"id", album.id}, {"name", album.name},
                                  {"quick", album.id == QuickCollectionId}, {"smart", album.kind == CatalogAlbum::Smart},
                                  {"search", filter.search}, {"rating", filter.minimumRating},
                                  {"flag", filter.flag}, {"label", filter.label}, {"order", filter.order}});
    }
    return result;
}

CatalogAlbum *Backend::findAlbum(const QString &id) {
    const auto album = std::find_if(m_albums.begin(), m_albums.end(), [&](const CatalogAlbum &entry) {
        return entry.id == id;
    });
    return album == m_albums.end() ? nullptr : &*album;
}

void Backend::selectAlbum(const QString &id) {
    const auto *collection = findAlbum(id);
    if (id == m_activeAlbum || (!id.isEmpty() && (!collection || collection->kind == CatalogAlbum::Stack)))
        return;
    const auto *previous = findAlbum(m_activeAlbum);
    const bool wasSmart = previous && previous->kind == CatalogAlbum::Smart;
    const bool isSmart = collection && collection->kind == CatalogAlbum::Smart;
    m_activeAlbum = id;
    if (!id.isEmpty())
        m_libraryModel.setFolder({});
    if (isSmart || wasSmart) {
        const auto filter = isSmart ? collection->filter : LibraryFilter{};
        m_libraryModel.setLibraryFilter(filter.search, filter.minimumRating, filter.flag, filter.label, filter.order);
    }
    refreshAlbumFilter();
    refreshStacks();
    emit albumsChanged();
}

void Backend::createAlbum(const QString &name) {
    const QString title = name.trimmed();
    if (!catalogWritable() || title.isEmpty())
        return;
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces), title, {}});
    queueAlbumSave();
}

void Backend::createSmartCollection(const QString &name) {
    const QString title = name.trimmed();
    if (!catalogWritable() || title.isEmpty())
        return;
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces), title, {},
                                CatalogAlbum::Smart, m_libraryModel.libraryFilter()});
    queueAlbumSave();
}

QStringList Backend::stackPhotoIds(const QStringList &paths) const {
    QStringList ids;
    QSet<QString> used;
    for (const auto &album : m_albums) {
        if (album.kind == CatalogAlbum::Stack)
            used.unite(QSet<QString>(album.photoIds.cbegin(), album.photoIds.cend()));
    }
    QList<int> rows;
    for (const auto &path : paths) {
        const int row = m_photoModel->rowForPath(path);
        if (row < 0 || used.contains(m_photos[row].id))
            return {};
        rows.append(row);
        used.insert(m_photos[row].id);
    }
    // Stacks keep library order, so the earliest photo is the cover regardless of mark order.
    std::sort(rows.begin(), rows.end());
    for (const int row : rows)
        ids.append(m_photos[row].id);
    return ids;
}

bool Backend::canCreateStack(const QStringList &paths) const {
    return paths.size() >= 2 && catalogWritable() && stackPhotoIds(paths).size() >= 2;
}

QString Backend::createStack(const QStringList &paths) {
    if (!catalogWritable())
        return {};
    const QStringList ids = stackPhotoIds(paths);
    if (ids.size() < 2)
        return {};
    const auto cover = std::find_if(m_photos.cbegin(), m_photos.cend(), [&](const Photo &photo) {
        return photo.id == ids.first();
    });
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                QFileInfo(cover->path).fileName(), ids, CatalogAlbum::Stack});
    refreshStacks();
    queueAlbumSave();
    return cover->path;
}

QVariantMap Backend::photoStack(int row) const {
    if (row < 0 || row >= m_photos.size())
        return {};
    for (const auto &stack : m_albums) {
        if (stack.kind != CatalogAlbum::Stack || !stack.photoIds.contains(m_photos[row].id))
            continue;
        const auto cover = std::find_if(m_photos.cbegin(), m_photos.cend(), [&](const Photo &photo) {
            return photo.id == stack.photoIds.first();
        });
        return {{"id", stack.id}, {"size", stack.photoIds.size()},
                {"expanded", m_expandedStacks.contains(stack.id)},
                {"cover", cover == m_photos.cend() ? QString{} : cover->path}};
    }
    return {};
}

void Backend::toggleStack(const QString &id) {
    const auto *stack = findAlbum(id);
    if (!stack || stack->kind != CatalogAlbum::Stack || m_catalogTransfer)
        return;
    if (!m_expandedStacks.remove(id))
        m_expandedStacks.insert(id);
    refreshStacks();
    emit albumsChanged();
}

void Backend::unstack(const QString &id) {
    const auto *stack = findAlbum(id);
    if (!catalogWritable() || !stack || stack->kind != CatalogAlbum::Stack)
        return;
    m_albums.removeIf([&](const CatalogAlbum &album) { return album.id == id; });
    m_expandedStacks.remove(id);
    refreshStacks();
    queueAlbumSave();
}

void Backend::addPhotoToAlbum(const QString &id, int row) {
    setAlbumMembership(id, row, true);
}

void Backend::removePhotoFromAlbum(const QString &id, int row) {
    setAlbumMembership(id, row, false);
}

void Backend::toggleQuickCollection(int row) {
    const auto *album = findAlbum(QuickCollectionId);
    if (album && row >= 0 && row < m_photos.size())
        setAlbumMembership(QuickCollectionId, row, !album->photoIds.contains(m_photos[row].id));
}

void Backend::setAlbumMembership(const QString &id, int row, bool included) {
    if (!catalogWritable() || row < 0 || row >= m_photos.size())
        return;
    auto *album = findAlbum(id);
    if (!album || album->kind != CatalogAlbum::Manual || album->photoIds.contains(m_photos[row].id) == included)
        return;
    if (included)
        album->photoIds.append(m_photos[row].id);
    else
        album->photoIds.removeOne(m_photos[row].id);
    if (id == m_activeAlbum)
        refreshAlbumFilter();
    queueAlbumSave();
}

void Backend::refreshAlbumFilter() {
    const auto *album = findAlbum(m_activeAlbum);
    if (!album || album->kind != CatalogAlbum::Manual) {
        m_libraryModel.setAlbumPaths(false, {});
        return;
    }
    QHash<QString, QString> pathsById;
    for (const auto &photo : std::as_const(m_photos))
        pathsById.insert(photo.id, photo.path);
    QStringList paths;
    for (const auto &id : album->photoIds)
        paths.append(pathsById.value(id));
    m_libraryModel.setAlbumPaths(true, paths);
}

void Backend::refreshStacks() {
    const auto *collection = findAlbum(m_activeAlbum);
    if (collection && collection->kind == CatalogAlbum::Smart) {
        m_libraryModel.setStacks({});
        return;
    }
    QList<LibraryPhotoModel::StackDisplay> stacks;
    QHash<QString, QString> pathsById;
    for (const auto &photo : std::as_const(m_photos))
        pathsById.insert(photo.id, photo.path);
    for (const auto &album : m_albums) {
        if (album.kind != CatalogAlbum::Stack)
            continue;
        QStringList paths;
        for (const auto &id : album.photoIds)
            paths.append(pathsById.value(id));
        stacks.append(LibraryPhotoModel::StackDisplay{std::move(paths), m_expandedStacks.contains(album.id)});
    }
    m_libraryModel.setStacks(stacks);
}

void Backend::queueAlbumSave() {
    m_albumsDirty = true;
    queueCatalogSave();
    emit albumsChanged();
}

QVariantMap Backend::photoCulling(int row) const {
    if (row < 0 || row >= m_photos.size())
        return {};
    const auto &culling = m_photos[row].culling;
    return {{"rating", culling.rating}, {"flag", culling.flag}, {"label", culling.label}};
}

void Backend::setPhotoCulling(int row, int rating, int flag, int label) {
    if (!catalogWritable() || row < 0 || row >= m_photos.size() ||
        rating < 0 || rating > 5 || flag < -1 || flag > 1 || label < 0 || label > 5)
        return;
    auto &photo = m_photos[row];
    if (photo.culling.rating == rating && photo.culling.flag == flag && photo.culling.label == label)
        return;
    photo.culling = {rating, flag, label};
    m_photoModel->setCulling(row, photo.culling);
    m_pendingChanges.append({photo.id, photo.path, photo.size, photo.edits(), "", photo.culling});
    queueCatalogSave();
    emit photoCullingChanged(row);
}

void Backend::select(int index) {
    if (!m_catalogTransfer && index >= 0 && index < m_photos.size() && index != m_selected)
        activatePhoto(index);
}

void Backend::activatePhoto(int index, QImage original) {
    finishAdjustment();
    ++m_sourceGeneration;
    m_selected = index;
    m_photos[index].missing = false;
    watchSelectedSource();
    m_originalPreview = std::move(original);
    const auto &path = m_photos[index].path;
    if (sourceReady() && m_thumbnailDemand.contains(path) && !m_thumbnails.contains(path))
        cacheThumbnail(path, resizedPreview(m_originalPreview, thumbnailBounds));
    refresh();
    queueCatalogSave();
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
    const auto &photo = m_photos[m_selected];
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
                                         id = photo.id, catalog = m_catalogPath] {
        QFileInfo info(path);
        info.stat();
        const auto expected = readOfflinePreview(catalog, id).fingerprint;
        if (!expected.isEmpty() && expected != importFingerprint(info, [] { return false; }))
            return QImage{};
        const QImage source = readPhoto(path);
        if (source.size() != size || !sameFileVersion(info, QFileInfo(path)))
            return QImage{};
        return mode == OriginalPixels ? source : developPhoto(source, edits);
    }));
}

void Backend::refresh(bool rebuildBase) {
    updateDetail();
    if (m_selected < 0) {
        m_fullPreview = {};
        m_preview = {};
        m_histogram.clear();
        ++m_revision;
        emit changed();
        return;
    }
    const auto &photo = m_photos[m_selected];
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
    auto &photo = m_photos[m_selected];
    if (photo.edits() == edits)
        return;
    photo.history.resize(photo.step + 1);
    photo.history.append(edits);
    ++photo.step;
    refresh(rebuildBase);
    if (m_activeControl < 0)
        queueCurrentEdit();
}

int Backend::controlMinimum(int control) const {
    return Adjustments::minimum(static_cast<Adjustments::Control>(control));
}

int Backend::controlMaximum(int control) const {
    return Adjustments::maximum(static_cast<Adjustments::Control>(control));
}

void Backend::adjust(int control, int value) {
    if (m_catalogTransfer || !sourceReady() || control < 0 || control >= Adjustments::Count)
        return;
    auto &photo = m_photos[m_selected];
    auto edits = photo.edits();
    const auto kind = static_cast<Adjustments::Control>(control);
    value = std::clamp(value, Adjustments::minimum(kind), Adjustments::maximum(kind));
    if (edits.values[control] == value)
        return;
    if (m_activeControl != control)
        finishAdjustment();
    edits.values[control] = value;
    const bool rebuildBase = kind < Adjustments::Texture;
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
    if (!m_catalogTransfer && canUndo()) {
        --m_photos[m_selected].step;
        refresh();
        queueCurrentEdit();
    }
}

void Backend::redo() {
    finishAdjustment();
    if (!m_catalogTransfer && canRedo()) {
        ++m_photos[m_selected].step;
        refresh();
        queueCurrentEdit();
    }
}

void Backend::reset() {
    finishAdjustment();
    if (!m_catalogTransfer && sourceReady())
        push({});
}

void Backend::rotate(bool clockwise) {
    finishAdjustment();
    if (m_catalogTransfer || !sourceReady())
        return;
    const auto &photo = m_photos[m_selected];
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
    if (m_catalogTransfer || !sourceReady() || !qIsFinite(rect.left()) || !qIsFinite(rect.top()) ||
        !qIsFinite(rect.right()) || !qIsFinite(rect.bottom()))
        return;
    const auto bounded = rect.intersected(QRectF(0, 0, 1, 1));
    if (bounded.isEmpty())
        return;

    finishAdjustment();
    const auto &photo = m_photos[m_selected];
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
    connect(picker, &FilePicker::openSelected, this, &Backend::importSelectionReady);
    connect(picker, &FilePicker::importFolderSelected, this, &Backend::scanImportFolder);
    connect(picker, &FilePicker::replacementPhotoSelected, this, [this](const QUrl &url) {
        if (m_selected >= 0 && m_photos[m_selected].id == std::exchange(m_relinkSelection, {}))
            relinkOriginal(url);
    });
    connect(picker, &FilePicker::importDestinationSelected, this, [this](const QUrl &url) {
        if (url.isLocalFile())
            emit importDestinationSelected(url.toLocalFile());
    });
    connect(picker, &FilePicker::exportSelected, this, [this](const QUrl &url) {
        if (m_selected == m_exportSelection)
            exportPhoto(url);
        else
            emit statusChanged(6);
    });
    connect(picker, &FilePicker::catalogBackupDestinationSelected, this, &Backend::createCatalogBackup);
    connect(picker, &FilePicker::catalogBackupSourceSelected, this, &Backend::catalogRestoreSelected);
    connect(picker, &FilePicker::failed, this, &Backend::pickerFailed);
}

void Backend::chooseImportDestination() {
    if (m_picker && !m_busy)
        m_picker->openImportDestination();
}

void Backend::openPicker() {
    if (m_picker && !m_busy && m_catalogLoadError.isEmpty())
        m_picker->openPhotos();
}

void Backend::exportCurrent() {
    if (m_picker && !m_busy && sourceReady()) {
        m_exportSelection = m_selected;
        m_picker->exportPhoto(suggestedExport());
    }
}

// Library Grid View support methods - Issue #5

// Returns list of unique folder paths from catalog photos (using CatalogPhoto struct)
Q_INVOKABLE QVariantList Backend::folders() const {
    QVariantList result;
    
    // Access pending changes which are CatalogPhoto with folder member
    QSet<QString> seenFolders;
    
    for (const auto &photo : std::as_const(m_pendingChanges)) {
        if (!photo.path.isEmpty()) {
            QString folder = photo.folder;
            
            // Fallback to path-based extraction if folder is empty
            if (folder.isEmpty()) {
                folder = QFileInfo(photo.path).dir().absolutePath();
            }
            
            if (folder.isEmpty()) {
                folder = "/";
            }
            
            if (!seenFolders.contains(folder)) {
                seenFolders.insert(folder);
                result.append(folder);
            }
        }
    }
    
    return result;
}

// Returns photos in a specific folder (using CatalogPhoto struct)
Q_INVOKABLE QVariantList Backend::photosForFolder(const QString &folder) const {
    QVariantList result;
    
    for (const auto &photo : std::as_const(m_pendingChanges)) {
        // Extract folder from path if not stored
        QString photoFolder = photo.folder;
        
        if (photoFolder.isEmpty()) {
            photoFolder = QFileInfo(photo.path).dir().absolutePath();
        }
        
        // Compare folders - simple string match for now
        if (photoFolder == folder || folder.isEmpty()) {
            QVariantMap entry;
            entry["path"] = photo.path;
            result.append(entry);
        }
    }
    
    return result;
}

// Return photos filtered by folder name from model (empty string = all)
Q_INVOKABLE QVariantList Backend::photosFilteredByFolder(const QString &folder) const {
    QVariantList result;
    
    if (!m_photoModel) {
        return result;
    }

    for (int row = 0; row < m_photoModel->rowCount(); ++row) {
        QModelIndex idx = m_photoModel->index(row, 0);
        
        // Get path from model using DisplayRole
        QString path = m_photoModel->data(idx, Qt::DisplayRole).toString();
        
        if (path.isEmpty()) continue;
        
        // Extract folder from path for comparison
        QString photoFolder = QFileInfo(path).dir().absolutePath();
        
        // If folder parameter is empty, return all photos
        // Otherwise filter by matching folder name
        if (folder.isEmpty() || photoFolder == folder) {
            result.append(QVariant::fromValue(path));
        }
    }
    
    return result;
}

// Library Grid View support methods - Issue #5
