#pragma once

#include "catalog.h"
#include "editpresets.h"
#include "metadatapresets.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <functional>
#include <optional>

class CatalogSession;
class ImportController;

// Watch folders (issue #240): folders, stored in the catalog, whose new photos are imported while
// Photo Lab is open, by reference or as copies with the watch's naming and presets. Nothing runs when
// Photo Lab is closed (maintainer decision 2).
//
// Each scan lists a folder's own photos (not its subfolders, hidden files, or symlinks). The files there
// when the watch starts (added, or the catalog opened) are left alone; a file that appears later is
// pending until it has been seen twice, at least the stability interval apart, with the same size and
// modification time, is not empty, and opens for reading: only then is it imported, once for the
// session. A file still being written keeps changing and stays pending. Scans run when the folder
// changes (QFileSystemWatcher) and on a timer, and an import that can't start now (the catalog is busy)
// is tried again on the next scan. A cancelled copy import's files are tried again too; the ones already
// copied are then skipped as duplicates. Removing a watch stops it and releases its folder.
class WatchFolders : public QObject {
    Q_OBJECT
public:
    // A preset name to the preset to apply: an empty optional for no name, nullopt when it's missing.
    using EditPresetResolver = std::function<std::optional<std::optional<EditPreset>>(const QString &)>;
    using MetadataPresetResolver = std::function<std::optional<std::optional<MetadataPreset>>(const QString &)>;

    static constexpr int defaultStabilityMs = 2000;

    WatchFolders(CatalogSession &catalog, ImportController &import);

    void setPresetResolvers(EditPresetResolver edit, MetadataPresetResolver metadata);
    // How long a new file must keep its size and time, and how often the folders are scanned (0 for
    // no timer: scans then run only on folder changes and scan()). For tests.
    void setTiming(int stabilityMs, int pollMs);

    QList<CatalogWatchFolder> folders() const { return m_folders; }
    // Each watch as QML shows it: its catalog fields and its state, "watching", "missing" (the folder
    // can't be read), "destinationMissing", or "presetMissing".
    QVariantList list() const;
    // The folders of a loaded or restored catalog, each starting afresh from what it holds now.
    void replace(const QList<CatalogWatchFolder> &folders);
    // Adds a watch and saves it. Returns its id, or why it wasn't added: "catalog" (no catalog that can
    // be written), "folder" (not a readable folder), "duplicate", "destination" (a copy watch without a
    // writable folder, or into the watched folder itself), "template", "editPreset", or "metadataPreset".
    QString add(CatalogWatchFolder watch);
    bool remove(const QString &id);
    // Scans every watch now.
    void scan();
    QStringList watchedDirectories() const { return m_watcher.directories(); }

signals:
    void changed();

private:
    struct Pending {
        qint64 size = -1;
        QDateTime modified;
        QElapsedTimer unchanged;
    };
    struct State {
        bool started = false;
        // Files imported, or there when the watch started, by path: never imported again this session.
        QSet<QString> handled;
        QHash<QString, Pending> pending;
        QString status = QStringLiteral("watching");
    };
    // The files of the copy import a watch started, until it finishes.
    struct Running {
        QString id;
        QStringList paths;
    };
    void scan(const CatalogWatchFolder &watch, State &state);
    void setStatus(State &state, const QString &status);
    void updateTimer();
    void copyImportFinished(bool cancelled);

    CatalogSession &m_catalog;
    ImportController &m_import;
    EditPresetResolver m_editPreset;
    MetadataPresetResolver m_metadataPreset;
    QList<CatalogWatchFolder> m_folders;
    QHash<QString, State> m_states;
    std::optional<Running> m_running;
    QFileSystemWatcher m_watcher;
    QTimer m_timer;
    int m_stabilityMs = defaultStabilityMs;
    int m_pollMs = defaultStabilityMs;
    bool m_scanning = false;
};
