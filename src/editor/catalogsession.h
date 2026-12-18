#pragma once

#include "catalog.h"
#include "catalogsettings.h"
#include "photolibrary.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>

// Which of a photo's metadata a save writes. Each part left out is saved as nullopt, so its
// stored rows stay untouched: edits and culling don't rewrite metadata they didn't change.
struct MetadataParts {
    bool edited = false;
    bool source = false;
    // The photo's named snapshots (issue #16).
    bool snapshots = false;
    // Its undo history: saves that can't change it (culling, metadata, snapshots) leave it out, so they
    // don't rewrite up to 100 rows each.
    bool history = true;
};

// The open catalog file: its path, process lock, load and save errors, the busy flag, the queue of
// photo and album changes waiting to be saved, and backup and restore transfers. One save runs at a
// time; changes queued meanwhile go into a single follow-up save. A failed save keeps its changes
// until retrySave. A catalog that failed to load stays locked so it can be restored, but is never
// written. Loading and restoring hand the catalog's contents to the owner through loaded and
// restored, which applies them to the library.
class CatalogSession : public QObject {
    Q_OBJECT
public:
    explicit CatalogSession(const PhotoLibrary &library);

    QString path() const { return m_path; }
    bool enabled() const { return !m_path.isEmpty(); }
    // Whether this process holds the catalog's lock.
    bool locked() const { return bool(m_lock); }
    // Workers capture this, so the lock outlives their database connections.
    std::shared_ptr<QLockFile> lock() const { return m_lock; }
    bool busy() const { return m_busy; }
    bool saving() const { return m_saving; }
    QString loadError() const { return m_loadError; }
    QString saveError() const { return m_saveError; }
    bool transfer() const { return m_transfer; }
    QString transferError() const { return m_transferError; }
    QString recoveryPath() const { return m_recoveryPath; }
    // Whether photo and album changes may be written now.
    bool writable() const;
    bool canRestore() const;
    bool canBackup() const;
    // Whether another catalog may be opened in place of this one now (issue #243): nothing loading or
    // transferring, no failed save waiting for a retry, and the transfer gate open. A save running or
    // asked for doesn't stop it: switchTo waits for it. A catalog that failed to load can be left.
    bool canSwitch() const;
    // A note about which catalog is open, such as why the last one couldn't be reopened (issue #243).
    QString notice() const { return m_notice; }
    void setNotice(const QString &notice);

    // Supplies the albums to write when a save starts after markAlbumsDirty.
    void setAlbumsProvider(std::function<QList<CatalogAlbum>()> albums) { m_albums = std::move(albums); }
    // Supplies the custom orders to write when a save starts after markOrdersDirty (issue #234).
    void setOrdersProvider(std::function<CatalogOrders()> orders) { m_orders = std::move(orders); }
    // Supplies the watch folders to write when a save starts after markWatchFoldersDirty (issue #240).
    void setWatchFoldersProvider(std::function<QList<CatalogWatchFolder>()> watchFolders) {
        m_watchFolders = std::move(watchFolders);
    }
    // Whether a backup or restore may start now, besides the session's own state.
    void setTransferGate(std::function<bool()> gate) { m_transferGate = std::move(gate); }
    // Told the key of each library photo queued by enqueuePhoto, whose edits may have changed, so its
    // thumbnail can follow them (issue #244).
    void setPhotoQueuedObserver(std::function<void(const QString &key)> observer) {
        m_photoQueued = std::move(observer);
    }

    // Emits busyChanged, then catalogAvailabilityChanged.
    void setBusy(bool busy);
    // Loads the catalog at path once. On success emits loaded with busy still set; the owner
    // applies the contents and clears busy.
    void open(const QString &path);
    // Forgets a catalog that failed to load, releasing its lock, so open can take another.
    void abandon();
    // Opens the catalog at path in place of this one, as a transfer (issue #243): once every pending save
    // has finished, a worker locks and loads it (creating it when create, refusing an existing file then,
    // and refusing a missing file otherwise). Only when that succeeds is this catalog closed, after a
    // scheduled backup of it when backup is given; switched then carries the new catalog's contents.
    // Otherwise the open catalog stays as it was, and the transfer error says why.
    void switchTo(const QString &path, bool create, const std::optional<BackupSchedule> &backup);
    // Writes a scheduled backup of the catalog as a transfer (issue #243); false when no backup can
    // start now.
    bool startScheduledBackup(const BackupSchedule &schedule);

    // Adds a photo to the next save without starting it. Never while a transfer runs: a restore would
    // otherwise write the photo's earlier state into the restored catalog.
    void enqueue(const CatalogPhoto &photo) { m_pendingChanges.append(photo); }
    // Drops queued, unsaved removals of the photos with ids, which are being put back: a save holding a
    // removal drops every other change to that photo.
    void dropQueuedRemovals(const QSet<QString> &ids) {
        m_pendingChanges.removeIf([&](const CatalogPhoto &photo) { return photo.remove && ids.contains(photo.id); });
    }
    // Adds a library photo's current edits and culling to the next save, keeping its saved folder,
    // with its edited metadata or cached source metadata when parts asks for them.
    void enqueuePhoto(const PhotoLibrary::Photo &photo, MetadataParts parts = {}) {
        CatalogPhoto record{photo.id, photo.path, photo.size, photo.edits(), "", photo.culling};
        record.pngExifOrientation = photo.pngExifOrientation;
        record.copyOf = photo.copyOf;
        record.versionName = photo.versionName;
        // The undo history goes with every save that may have changed the edits (issue #16).
        if (parts.history)
            record.history = photo.catalogHistory();
        if (parts.snapshots)
            record.snapshots = photo.snapshots;
        if (parts.edited)
            record.metadata = photo.metadata;
        if (parts.source)
            record.source = photo.source;
        enqueue(record);
        if (m_photoQueued)
            m_photoQueued(photo.key());
    }
    // Adds a change to the keyword tree to the next save, ahead of its photos (issue #236). The library's
    // photos must already name their keywords as after the change: the metadata of photos waiting to be
    // saved is taken from the library again, so they don't bring back a path the change replaced.
    void enqueueKeywordChange(const CatalogKeywordChange &change);
    // Writes the library's keyword sets with the next save.
    void markKeywordSetsDirty() { m_keywordSetsDirty = true; }
    // Writes the albums with the next save.
    void markAlbumsDirty() { m_albumsDirty = true; }
    // Drops an album write that is no longer wanted, after a new catalog's albums were applied.
    void clearAlbumsDirty() { m_albumsDirty = false; }
    // Writes the custom orders with the next save, or drops that write for a new catalog.
    void markOrdersDirty() { m_ordersDirty = true; }
    void clearOrdersDirty() { m_ordersDirty = false; }
    // Writes the watch folders with the next save, or drops that write for a new catalog.
    void markWatchFoldersDirty() { m_watchFoldersDirty = true; }
    void clearWatchFoldersDirty() { m_watchFoldersDirty = false; }
    // Drops keyword changes for a catalog that was replaced.
    void clearKeywordChanges() {
        m_keywordChanges.clear();
        m_keywordSetsDirty = false;
    }
    // Asks for a save, starting it unless one is running or a failed save awaits retrySave.
    void queueSave();
    void retrySave();

    // Marks a transfer as running and sets busy.
    void beginTransfer();
    // Records the transfer's result, clears busy, emits statusChanged(successStatus) on success,
    // then transferFinished.
    void finishTransfer(const QString &error, int successStatus);
    // Shows error as a transfer error without running a transfer.
    void setTransferError(const QString &error);

    void createBackup(const QUrl &url);
    void restoreBackup(const QUrl &url);

signals:
    void catalogChanged();
    void catalogAvailabilityChanged();
    void busyChanged();
    void statusChanged(int status);
    void catalogRestored();
    // The catalog opened by open, still busy.
    void loaded(const CatalogContents &catalog);
    // A restored catalog to apply, before catalogRestored.
    void restored(const CatalogContents &catalog);
    // Any transfer ended, after its status.
    void transferFinished();
    // The catalog opened by open couldn't be loaded; loadError says why.
    void openFailed();
    // Another catalog replaced this one (switchTo), to apply, before its transfer finishes.
    void switched(const CatalogContents &catalog);
    // A scheduled backup of catalog ended: written to path, or failed with error.
    void scheduledBackupFinished(const QString &catalog, const QString &path, const QString &error);

private:
    void startSave();
    // Starts the switch asked for by switchTo once no save is running or asked for.
    void continueSwitch();
    // Replaces the metadata each queued photo carries with the library's current metadata.
    void refreshQueuedMetadata(QList<CatalogPhoto> &photos) const;

    const PhotoLibrary &m_library;
    std::function<QList<CatalogAlbum>()> m_albums;
    std::function<CatalogOrders()> m_orders;
    bool m_ordersDirty = false;
    std::function<QList<CatalogWatchFolder>()> m_watchFolders;
    bool m_watchFoldersDirty = false;
    std::function<bool()> m_transferGate;
    std::function<void(const QString &)> m_photoQueued;
    QString m_path;
    std::shared_ptr<QLockFile> m_lock;
    QString m_loadError;
    QString m_saveError;
    bool m_busy = false;
    QList<CatalogPhoto> m_pendingChanges;
    bool m_albumsDirty = false;
    QList<CatalogKeywordChange> m_keywordChanges;
    bool m_keywordSetsDirty = false;
    bool m_saving = false;
    bool m_saveRequested = false;
    bool m_transfer = false;
    QString m_transferError;
    QString m_recoveryPath;
    QString m_notice;
    struct Switch {
        QString path;
        bool create = false;
        std::optional<BackupSchedule> backup;
        // Whether its worker runs: a save ending meanwhile doesn't start another.
        bool started = false;
    };
    std::optional<Switch> m_switch;
};

namespace catalog_session_testing {
// Runs at the start of each backup and restore worker, so a test can hold a transfer while other
// work finishes. Empty removes it.
void setTransferHook(std::function<void()> hook);
// Runs at the start of each catalog save worker, so a test can hold a save until it chooses. Empty
// removes it.
void setSaveHook(std::function<void()> hook);
}
