#include "catalogsession.h"

#include "imaging/photo_io.h"
#include "photolibrary.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLockFile>
#include <QMutex>
#include <QtConcurrentRun>
#include <algorithm>
#include <optional>
#include <utility>

namespace {
QMutex hookMutex;
std::function<void()> transferHook;
std::function<void()> saveHook;

void runHook(const std::function<void()> &stored) {
    std::function<void()> hook;
    {
        QMutexLocker lock(&hookMutex);
        hook = stored;
    }
    if (hook)
        hook();
}

void transferStarted() { runHook(transferHook); }
} // namespace

namespace catalog_session_testing {
void setTransferHook(std::function<void()> hook) {
    QMutexLocker lock(&hookMutex);
    transferHook = std::move(hook);
}

void setSaveHook(std::function<void()> hook) {
    QMutexLocker lock(&hookMutex);
    saveHook = std::move(hook);
}
}

CatalogSession::CatalogSession(const PhotoLibrary &library)
    : m_library(library), m_albums([] { return QList<CatalogAlbum>{}; }), m_orders([] { return CatalogOrders{}; }),
      m_watchFolders([] { return QList<CatalogWatchFolder>{}; }),
      m_transferGate([] { return true; }) {}

bool CatalogSession::writable() const {
    // A catalog that failed to load stays locked for restore, but must never be written.
    return m_lock && !m_transfer && m_loadError.isEmpty();
}

bool CatalogSession::canRestore() const {
    return m_lock && !m_busy && !m_saving && !m_saveRequested && m_transferGate();
}

bool CatalogSession::canBackup() const {
    return canRestore() && m_loadError.isEmpty();
}

bool CatalogSession::canSwitch() const {
    return !m_busy && !m_transfer && !m_switch && m_saveError.isEmpty() && m_transferGate();
}

void CatalogSession::setNotice(const QString &notice) {
    if (m_notice == notice)
        return;
    m_notice = notice;
    emit catalogChanged();
}

void CatalogSession::setBusy(bool busy) {
    m_busy = busy;
    emit busyChanged();
    emit catalogAvailabilityChanged();
}

void CatalogSession::open(const QString &path) {
    if (path.isEmpty() || enabled())
        return;
    m_path = path;
    setBusy(true);
    emit catalogChanged();
    auto *watcher = new QFutureWatcher<CatalogContents>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock] {
        const auto catalog = watcher->result();
        watcher->deleteLater();
        m_lock = catalog.lock;
        m_loadError = catalog.error;
        emit catalogChanged();
        if (!m_loadError.isEmpty()) {
            setBusy(false);
            emit openFailed();
            return;
        }
        emit loaded(catalog);
    });
    watcher->setFuture(QtConcurrent::run([path] { return loadCatalog(path); }));
}

void CatalogSession::abandon() {
    if (m_busy || m_loadError.isEmpty())
        return;
    m_path.clear();
    m_lock.reset();
    m_loadError.clear();
    m_recoveryPath.clear();
    emit catalogChanged();
    emit catalogAvailabilityChanged();
}

namespace {
struct SwitchResult {
    CatalogContents catalog;
    QString error;
    std::optional<ScheduledBackup> backup;
};
}

void CatalogSession::switchTo(const QString &path, bool create, const std::optional<BackupSchedule> &backup) {
    if (path.isEmpty() || !canSwitch())
        return;
    m_switch = Switch{path, create, backup};
    // Nothing new is queued from here: writable() is false during a transfer.
    beginTransfer();
    continueSwitch();
}

void CatalogSession::continueSwitch() {
    if (!m_switch || m_switch->started || m_saving)
        return;
    if (!m_saveError.isEmpty()) {
        const auto request = *std::exchange(m_switch, std::nullopt);
        finishTransfer(tr("Could not open the catalog %1: the open catalog's changes couldn't be saved. "
                          "It stays open; retry the save first.").arg(request.path), 0);
        return;
    }
    if (m_saveRequested) {
        startSave();
        return;
    }
    m_switch->started = true;
    const Switch request = *m_switch;
    auto *watcher = new QFutureWatcher<SwitchResult>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, request] {
        const SwitchResult result = watcher->result();
        watcher->deleteLater();
        m_switch.reset();
        if (!result.error.isEmpty()) {
            finishTransfer(tr("Could not open the catalog %1. %2 The open catalog stays open.")
                               .arg(request.path, result.error), 0);
            // A save asked for meanwhile runs now, into the catalog that stayed open.
            startSave();
            return;
        }
        const QString previous = m_path;
        m_path = request.path;
        m_lock = result.catalog.lock;
        m_loadError.clear();
        m_recoveryPath.clear();
        m_notice.clear();
        // Nothing was queued for the closed catalog after its last save; none of it may reach this one.
        m_pendingChanges.clear();
        clearKeywordChanges();
        m_albumsDirty = m_ordersDirty = m_watchFoldersDirty = m_saveRequested = false;
        emit switched(result.catalog);
        QString error;
        if (result.backup) {
            emit scheduledBackupFinished(previous, result.backup->path, result.backup->error);
            if (!result.backup->error.isEmpty())
                error = tr("The catalog %1 is open, but the scheduled backup of %2 failed. %3")
                            .arg(request.path, previous, result.backup->error);
        }
        finishTransfer(error, 46);
    });
    watcher->setFuture(QtConcurrent::run([request, previous = m_path, previousLock = m_lock,
                                          previousReadable = m_loadError.isEmpty()] {
        SwitchResult result;
        const QFileInfo file(request.path);
        if (request.create && (file.exists() || file.isSymLink())) {
            result.error = QCoreApplication::translate("CatalogSession", "A file with that name already exists; "
                                                       "open it with Open catalog, or choose a new name.");
            return result;
        }
        if (!request.create && !file.isFile()) {
            result.error = QCoreApplication::translate("CatalogSession", "There is no catalog file there.");
            return result;
        }
        result.catalog = loadCatalog(request.path);
        if (!result.catalog.error.isEmpty()) {
            result.error = result.catalog.error;
            result.catalog.lock.reset();
            return result;
        }
        // The catalog being closed is still locked by this process while it is backed up.
        if (request.backup && previousLock && previousReadable)
            result.backup = writeScheduledBackup(previous, *request.backup, QDateTime::currentDateTimeUtc());
        return result;
    }));
}

bool CatalogSession::startScheduledBackup(const BackupSchedule &schedule) {
    if (!canBackup())
        return false;
    beginTransfer();
    auto *watcher = new QFutureWatcher<ScheduledBackup>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, catalog = m_path] {
        const ScheduledBackup result = watcher->result();
        watcher->deleteLater();
        emit scheduledBackupFinished(catalog, result.path, result.error);
        finishTransfer(result.error.isEmpty() ? QString() : tr("The scheduled catalog backup failed. %1").arg(result.error),
                       47);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, schedule, catalogLock = m_lock] {
        Q_UNUSED(catalogLock);
        transferStarted();
        return writeScheduledBackup(path, schedule, QDateTime::currentDateTimeUtc());
    }));
    return true;
}

void CatalogSession::queueSave() {
    if (!m_lock || !m_loadError.isEmpty())
        return;
    m_saveRequested = true;
    startSave();
}

void CatalogSession::startSave() {
    // While a switch's worker runs, a save would go to the catalog being closed; it waits (issue #243).
    if (m_saving || !m_saveRequested || !m_saveError.isEmpty() || (m_switch && m_switch->started))
        return;
    m_saving = true;
    m_saveRequested = false;
    emit catalogAvailabilityChanged();
    const QList<CatalogPhoto> changes = std::exchange(m_pendingChanges, {});
    const auto albums = std::exchange(m_albumsDirty, false) ? std::optional{m_albums()} : std::nullopt;
    const QList<CatalogKeywordChange> keywordChanges = std::exchange(m_keywordChanges, {});
    const auto keywordSets =
        std::exchange(m_keywordSetsDirty, false) ? std::optional{m_library.keywordSets()} : std::nullopt;
    const auto orders = std::exchange(m_ordersDirty, false) ? std::optional{m_orders()} : std::nullopt;
    const auto watchFolders =
        std::exchange(m_watchFoldersDirty, false) ? std::optional{m_watchFolders()} : std::nullopt;
    const QString selection = m_library.selectedId();
    emit catalogChanged();

    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, eventLock, changes, keywordChanges, savedAlbums = albums.has_value(),
             savedSets = keywordSets.has_value(), savedOrders = orders.has_value(),
             savedWatchFolders = watchFolders.has_value()] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (!error.isEmpty()) {
            m_pendingChanges = changes + m_pendingChanges;
            m_albumsDirty |= savedAlbums;
            m_ordersDirty |= savedOrders;
            m_watchFoldersDirty |= savedWatchFolders;
            m_keywordChanges = keywordChanges + m_keywordChanges;
            m_keywordSetsDirty |= savedSets;
            // A tree change queued while this save ran applies before these photos on the retry, so
            // they take the library's keywords, named as after it (issue #236).
            if (!m_keywordChanges.isEmpty())
                refreshQueuedMetadata(m_pendingChanges);
            m_saveRequested = true;
            m_saveError = error;
        }
        m_saving = false;
        if (m_saveRequested && m_saveError.isEmpty())
            startSave();
        else {
            emit catalogChanged();
            emit catalogAvailabilityChanged();
            // A switch to another catalog waited for this save (issue #243).
            continueSwitch();
        }
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, changes, selection, albums, keywordChanges, keywordSets,
                                          orders, watchFolders, catalogLock = m_lock] {
        // Keep the process lock until the worker has closed its database connection.
        Q_UNUSED(catalogLock);
        runHook(saveHook);
        return saveCatalog(path, changes, selection, albums, keywordChanges, keywordSets, orders, watchFolders);
    }));
}

void CatalogSession::enqueueKeywordChange(const CatalogKeywordChange &change) {
    m_keywordChanges.append(change);
    refreshQueuedMetadata(m_pendingChanges);
}

void CatalogSession::refreshQueuedMetadata(QList<CatalogPhoto> &photos) const {
    for (auto &photo : photos) {
        if (!photo.metadata || photo.id.isEmpty())
            continue;
        const int row = m_library.rowForKey(photo.id);
        if (m_library.contains(row))
            photo.metadata = m_library.photo(row).metadata;
    }
}

void CatalogSession::retrySave() {
    if (m_saveError.isEmpty())
        return;
    m_saveError.clear();
    startSave();
}

void CatalogSession::beginTransfer() {
    m_transfer = true;
    m_transferError.clear();
    setBusy(true);
    emit catalogChanged();
}

void CatalogSession::finishTransfer(const QString &error, int successStatus) {
    m_transferError = error;
    m_transfer = false;
    setBusy(false);
    emit catalogChanged();
    if (error.isEmpty())
        emit statusChanged(successStatus);
    emit transferFinished();
}

void CatalogSession::setTransferError(const QString &error) {
    m_transferError = error;
    emit catalogChanged();
}

void CatalogSession::createBackup(const QUrl &url) {
    if (!canBackup() || !url.isLocalFile())
        return;
    const QString destination = url.toLocalFile();
    const auto &photos = m_library.photos();
    if (std::any_of(photos.cbegin(), photos.cend(), [&](const PhotoLibrary::Photo &photo) {
            return sameFile(photo.path, destination);
        })) {
        emit statusChanged(3);
        return;
    }
    const QString suffix = QFileInfo(destination).suffix().toLower();
    if (suffix != "sqlite3" && suffix != "sqlite") {
        setTransferError(tr("Choose a .sqlite3 or .sqlite file for the catalog backup."));
        return;
    }
    beginTransfer();
    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock] {
        const QString error = watcher->result();
        watcher->deleteLater();
        finishTransfer(error, 7);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, destination, catalogLock = m_lock] {
        Q_UNUSED(catalogLock);
        transferStarted();
        return backupCatalog(path, destination);
    }));
}

void CatalogSession::restoreBackup(const QUrl &url) {
    if (!canRestore() || !url.isLocalFile())
        return;
    beginTransfer();
    auto *watcher = new QFutureWatcher<CatalogRestore>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock] {
        const auto result = watcher->result();
        watcher->deleteLater();
        QString error = result.error;
        if (error.isEmpty()) {
            m_loadError.clear();
            m_recoveryPath = result.recoveryPath;
            // Changes queued for the replaced catalog must not reach the restored one.
            m_pendingChanges.clear();
            clearKeywordChanges();
            m_ordersDirty = false;
            m_watchFoldersDirty = false;
            emit restored(result.catalog);
            emit catalogRestored();
        } else if (!result.recoveryPath.isEmpty()) {
            // A failed restore can still have preserved the catalog it would have replaced.
            m_recoveryPath = result.recoveryPath;
            error += QLatin1Char(' ') + tr("A copy of the catalog from before the restore is in %1.")
                .arg(QFileInfo(result.recoveryPath).absolutePath());
        }
        finishTransfer(error, 8);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, source = url.toLocalFile(),
                                          readable = m_loadError.isEmpty(), catalogLock = m_lock] {
        Q_UNUSED(catalogLock);
        transferStarted();
        return restoreCatalog(path, source, readable);
    }));
}
