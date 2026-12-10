#include "backend.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoopLocker>
#include <QFutureWatcher>
#include <QImageReader>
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
#include "originalcheck.h"

namespace {
const QSize previewBounds(1280, 1280);

}

Backend::Backend(QObject *parent, qsizetype thumbnailCacheKiB)
    : QObject(parent), m_thumbnails(
          m_library, [this] { return m_catalogPath; },
          [this] { return !m_catalogTransfer && !m_loadingPreview; }, thumbnailCacheKiB),
      m_collections(m_library, {[this] { return catalogWritable(); },
                                [this] { return m_catalogTransfer; },
                                [this] {
                                    m_albumsDirty = true;
                                    queueCatalogSave();
                                },
                                [this](int row) {
                                    const auto &photo = m_library.photo(row);
                                    m_pendingChanges.append({photo.id, photo.path, photo.size, photo.edits(), "",
                                                             photo.culling});
                                    queueCatalogSave();
                                }}) {
    connect(&m_thumbnails, &ThumbnailCache::thumbnailChanged, this, &Backend::thumbnailChanged);
    connect(&m_collections, &CollectionsController::albumsChanged, this, &Backend::albumsChanged);
    connect(&m_collections, &CollectionsController::photoCullingChanged, this, &Backend::photoCullingChanged);
    connect(&m_sourceWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
        if (m_library.selected() < 0 || m_catalogTransfer || m_library.selectedPhoto().path != path)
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
    setComparePaths({});
    m_thumbnails.clear();
    m_originalPreview = {};
    m_exportSelection = -1;
    m_relinkSelection.clear();
    m_activeControl = -1;
    m_collections.replaceAlbums(catalog.albums);
    m_albumsDirty = false;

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
    m_thumbnails.loadNext();
}

void Backend::createCatalogBackup(const QUrl &url) {
    if (!canBackupCatalog() || !url.isLocalFile())
        return;
    const QString destination = url.toLocalFile();
    if (std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const Photo &photo) {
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
    if (m_loadingPreview || m_catalogTransfer || !m_catalogLoadError.isEmpty() ||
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
                                         id = photo.id, catalog = m_catalogPath] {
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
    if (m_catalogTransfer || !sourceMissing())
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
    beginCatalogTransfer();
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
    if (!m_catalogLock || m_library.selected() < 0)
        return;
    const auto &photo = m_library.selectedPhoto();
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
        ? std::optional{m_collections.albumList()} : std::nullopt;
    const QString selection = m_library.selectedId();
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
        } else if (pendingPaths.contains(path) || m_library.rowForPath(path) >= 0) {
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
    existingPaths.reserve(m_library.count());
    for (const auto &photo : m_library.photos())
        existingPaths.append(photo.path);

    setBusy(true);
    if (copying) {
        m_copyCancellation = std::make_shared<std::atomic_bool>(false);
        emit copyImportChanged();
    }
    const int firstRow = m_library.count();
    auto *watcher = new QFutureWatcher<ImportBatch>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::resultReadyAt, this, [this, watcher](int result) {
        auto batch = watcher->resultAt(result);
        if (batch.photos.isEmpty())
            return;
        for (const auto &photo : std::as_const(batch.photos)) {
            // Extract folder path from file path for library grid filtering
            QString folder = QFileInfo(photo.path).dir().absolutePath();
            
            if (m_catalogLock) {
                m_pendingChanges.append({photo.id, photo.path, photo.size, photo.edits(), folder, photo.culling});
            }
        }
        const int start = m_library.count();
        m_library.append(std::move(batch.photos));
        if (batch.selectFirst)
            activatePhoto(start, std::move(batch.firstPreview));
        else
            queueCatalogSave();
    });
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, lock, firstRow, copying, knownPaths] {
        const auto result = watcher->resultAt(watcher->future().resultCount() - 1);
        const int completed = m_library.count() - firstRow;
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
            Fingerprint fingerprint;
            if (!originals.pending.isEmpty() || !originals.fingerprints.isEmpty())
                fingerprint = fingerprintFile(info, cancelled);
            if (!fingerprint.digest.isEmpty()) {
                const auto matches = originals.fingerprints.values(fingerprint.digest);
                bool duplicate = std::any_of(matches.cbegin(), matches.cend(), [](const QFileInfo &original) {
                    return sameFileVersion(original, QFileInfo(original.filePath()));
                });
                while (!duplicate && !originals.pending.isEmpty() && !cancelled()) {
                    const QFileInfo original = originals.pending.takeLast();
                    const auto originalFingerprint = fingerprintFile(original, cancelled).digest;
                    if (!originalFingerprint.isEmpty())
                        originals.fingerprints.insert(originalFingerprint, original);
                    duplicate = originalFingerprint == fingerprint.digest;
                }
                // Reading same-size originals can take long enough for the candidate to change.
                if (!sameFileVersion(info, QFileInfo(path))) {
                    fingerprint = {};
                } else if (duplicate) {
                    ++duplicates;
                    continue;
                }
            }
            if (cancelled())
                break;

            FileStamp copiedStamp;
            const QString accepted = copying
                ? copyImportFile(info, destination, reservedPathKeys, cancelled, prefix, &copiedStamp) : path;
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
            if (fingerprint.digest.isEmpty())
                originals.pending.append(acceptedInfo);
            else
                originals.fingerprints.insert(fingerprint.digest, acceptedInfo);

            Photo photo;
            photo.path = accepted;
            photo.size = image.size();
            if (!catalog.isEmpty()) {
                photo.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!fingerprint.digest.isEmpty() && sameFileVersion(acceptedInfo, QFileInfo(accepted))) {
                    // A copy has its own stamp, recorded only when it is the inode that was verified.
                    if (accepted != path)
                        fingerprint.stamp = copiedStamp;
                    saveVerifiedOriginal(catalog, photo.id, fingerprint, image);
                } else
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
    if (std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const Photo &p) {
            return sameFile(p.path, path);
        })) {
        emit statusChanged(3);
        return;
    }
    setBusy(true);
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
        setBusy(false);
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run([source, path, edits, expectedSize = m_library.photo(index).size,
                                         id = m_library.photo(index).id, catalog = m_catalogPath] {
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
    watcher->setFuture(QtConcurrent::run([photos, catalog = m_catalogPath] {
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
    if (!m_catalogTransfer && index >= 0 && index < m_library.count() && index != m_library.selected())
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
                                         id = photo.id, catalog = m_catalogPath] {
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
    if (m_catalogTransfer || !sourceReady() || control < 0 || control >= Adjustments::Count)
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
    if (!m_catalogTransfer && canUndo()) {
        --m_library.selectedPhoto().step;
        refresh();
        queueCurrentEdit();
    }
}

void Backend::redo() {
    finishAdjustment();
    if (!m_catalogTransfer && canRedo()) {
        ++m_library.selectedPhoto().step;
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
    if (m_catalogTransfer || !sourceReady() || !qIsFinite(rect.left()) || !qIsFinite(rect.top()) ||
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
    connect(picker, &FilePicker::openSelected, this, &Backend::importSelectionReady);
    connect(picker, &FilePicker::importFolderSelected, this, &Backend::scanImportFolder);
    connect(picker, &FilePicker::replacementPhotoSelected, this, [this](const QUrl &url) {
        if (m_library.selected() >= 0 && m_library.selectedId() == std::exchange(m_relinkSelection, {}))
            relinkOriginal(url);
    });
    connect(picker, &FilePicker::importDestinationSelected, this, [this](const QUrl &url) {
        if (url.isLocalFile())
            emit importDestinationSelected(url.toLocalFile());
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
        m_exportSelection = m_library.selected();
        m_picker->exportPhoto(suggestedExport());
    }
}
