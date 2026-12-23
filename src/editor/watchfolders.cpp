#include "watchfolders.h"

#include "catalogsession.h"
#include "exportname.h"
#include "imaging/photo_io.h"
#include "importcontroller.h"
#include "importplan.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>
#include <algorithm>
#include <utility>

WatchFolders::WatchFolders(CatalogSession &catalog, ImportController &import)
    : m_catalog(catalog), m_import(import),
      m_editPreset([](const QString &name) {
          return name.isEmpty() ? std::optional<std::optional<EditPreset>>{std::optional<EditPreset>{}} : std::nullopt;
      }),
      m_metadataPreset([](const QString &name) {
          return name.isEmpty() ? std::optional<std::optional<MetadataPreset>>{std::optional<MetadataPreset>{}}
                                : std::nullopt;
      }) {
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { scan(); });
    connect(&m_timer, &QTimer::timeout, this, [this] { scan(); });
    connect(&m_import, &ImportController::copyImportFinished, this,
            [this](int, int, bool cancelled) { copyImportFinished(cancelled); });
}

void WatchFolders::copyImportFinished(bool cancelled) {
    // Only one import runs at a time, so a copy import finishing is the watch's when one is running.
    const auto running = std::exchange(m_running, std::nullopt);
    if (!cancelled || !running || !m_states.contains(running->id))
        return;
    // Cancelled: its files are new again, and wait to be imported on a later scan.
    auto &state = m_states[running->id];
    for (const auto &path : running->paths)
        state.handled.remove(path);
}

void WatchFolders::setPresetResolvers(EditPresetResolver edit, MetadataPresetResolver metadata) {
    m_editPreset = std::move(edit);
    m_metadataPreset = std::move(metadata);
}

void WatchFolders::setTiming(int stabilityMs, int pollMs) {
    m_stabilityMs = std::max(0, stabilityMs);
    m_pollMs = std::max(0, pollMs);
    updateTimer();
}

QVariantList WatchFolders::list() const {
    QVariantList result;
    for (const auto &watch : m_folders) {
        result.append(QVariantMap{{"id", watch.id},
                                  {"path", watch.path},
                                  {"copy", watch.copy},
                                  {"destination", watch.destination},
                                  {"dateFolders", watch.dateFolders},
                                  {"nameTemplate", watch.nameTemplate},
                                  {"editPreset", watch.editPreset},
                                  {"metadataPreset", watch.metadataPreset},
                                  {"state", m_states.value(watch.id).status}});
    }
    return result;
}

void WatchFolders::replace(const QList<CatalogWatchFolder> &folders) {
    if (const auto watched = m_watcher.directories(); !watched.isEmpty())
        m_watcher.removePaths(watched);
    // A catalog without watch folders replacing another one changes nothing QML shows.
    const bool same = m_folders.isEmpty() && folders.isEmpty();
    m_folders = folders;
    m_states.clear();
    for (const auto &watch : std::as_const(m_folders))
        m_states.insert(watch.id, State{});
    // Each starts from what its folder holds now.
    scan();
    updateTimer();
    if (!same)
        emit changed();
}

QString WatchFolders::add(CatalogWatchFolder watch) {
    if (!m_catalog.locked() || !m_catalog.loadError().isEmpty() || m_catalog.transfer())
        return QStringLiteral("catalog");
    const QFileInfo folder(watch.path);
    watch.path = folder.canonicalFilePath();
    if (watch.path.isEmpty() || !folder.isDir() || !folder.isReadable())
        return QStringLiteral("folder");
    for (const auto &other : std::as_const(m_folders))
        if (QFileInfo(other.path).canonicalFilePath() == watch.path || other.path == watch.path)
            return QStringLiteral("duplicate");
    if (watch.copy) {
        watch.destination = ImportController::copyDestination(watch.destination);
        if (watch.destination.isEmpty() || watch.destination == watch.path)
            return QStringLiteral("destination");
        if (!watch.nameTemplate.isEmpty() && !isValidNameTemplate(watch.nameTemplate))
            return QStringLiteral("template");
    } else {
        // Renaming applies to copies only: a reference import never renames an original (decision 4).
        watch.destination.clear();
        watch.dateFolders = false;
        watch.nameTemplate.clear();
    }
    if (!m_editPreset(watch.editPreset))
        return QStringLiteral("editPreset");
    if (!m_metadataPreset(watch.metadataPreset))
        return QStringLiteral("metadataPreset");
    watch.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_folders.append(watch);
    m_states.insert(watch.id, State{});
    // The files there now are the starting point; only later ones are imported.
    scan(m_folders.last(), m_states[watch.id]);
    m_catalog.markWatchFoldersDirty();
    m_catalog.queueSave();
    updateTimer();
    emit changed();
    return watch.id;
}

bool WatchFolders::remove(const QString &id) {
    const auto at = std::find_if(m_folders.begin(), m_folders.end(),
                                 [&](const CatalogWatchFolder &watch) { return watch.id == id; });
    if (at == m_folders.end() || !m_catalog.writable())
        return false;
    const QString path = at->path;
    m_folders.erase(at);
    m_states.remove(id);
    // The folder is released unless another watch names the same one.
    if (std::none_of(m_folders.cbegin(), m_folders.cend(), [&](const CatalogWatchFolder &watch) {
            return watch.path == path;
        }) && m_watcher.directories().contains(path))
        m_watcher.removePath(path);
    m_catalog.markWatchFoldersDirty();
    m_catalog.queueSave();
    updateTimer();
    emit changed();
    return true;
}

void WatchFolders::scan() {
    // An import's own signals can't start a second scan of the same list.
    if (m_scanning)
        return;
    m_scanning = true;
    // By id, since a scan may start an import whose signals reach the owner.
    const auto folders = m_folders;
    for (const auto &watch : folders) {
        if (m_states.contains(watch.id))
            scan(watch, m_states[watch.id]);
    }
    m_scanning = false;
}

void WatchFolders::setStatus(State &state, const QString &status) {
    if (state.status == status)
        return;
    state.status = status;
    emit changed();
}

void WatchFolders::scan(const CatalogWatchFolder &watch, State &state) {
    const QFileInfo folder(watch.path);
    if (!folder.isDir() || !folder.isReadable()) {
        // An unmounted card or a removed folder: when it comes back, it starts afresh.
        if (m_watcher.directories().contains(watch.path))
            m_watcher.removePath(watch.path);
        state.started = false;
        state.handled.clear();
        state.pending.clear();
        setStatus(state, QStringLiteral("missing"));
        return;
    }
    if (!m_watcher.directories().contains(watch.path))
        m_watcher.addPath(watch.path);

    const auto entries = QDir(watch.path).entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Name);
    QSet<QString> present;
    for (const auto &entry : entries) {
        if (isImportablePhoto(entry.fileName()))
            present.insert(entry.absoluteFilePath());
    }
    if (!state.started) {
        state.started = true;
        state.handled = present;
        state.pending.clear();
        setStatus(state, QStringLiteral("watching"));
        return;
    }
    // A file that went away before it was imported is forgotten.
    for (auto it = state.pending.begin(); it != state.pending.end();)
        it = present.contains(it.key()) ? std::next(it) : state.pending.erase(it);

    QStringList ready;
    for (const auto &path : std::as_const(present)) {
        if (state.handled.contains(path))
            continue;
        QFileInfo info(path);
        info.stat();
        const qint64 size = info.size();
        const QDateTime modified = info.lastModified();
        auto found = state.pending.find(path);
        if (found == state.pending.end()) {
            Pending pending{size, modified, {}};
            pending.unchanged.start();
            state.pending.insert(path, pending);
            continue;
        }
        if (found->size != size || found->modified != modified) {
            // Still being written: it must stay the same for a whole interval again.
            found->size = size;
            found->modified = modified;
            found->unchanged.restart();
            continue;
        }
        if (size <= 0 || found->unchanged.elapsed() < m_stabilityMs)
            continue;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        ready.append(path);
    }
    if (ready.isEmpty()) {
        if (state.pending.isEmpty() || state.status == QStringLiteral("missing"))
            setStatus(state, QStringLiteral("watching"));
        return;
    }
    ready.sort(Qt::CaseInsensitive);

    const auto edit = m_editPreset(watch.editPreset);
    const auto metadata = m_metadataPreset(watch.metadataPreset);
    // A preset deleted since the watch was added: nothing is imported without it, and the files wait.
    if (!edit || !metadata) {
        setStatus(state, QStringLiteral("presetMissing"));
        return;
    }
    if (watch.copy && ImportController::copyDestination(watch.destination).isEmpty()) {
        setStatus(state, QStringLiteral("destinationMissing"));
        return;
    }
    setStatus(state, QStringLiteral("watching"));
    const CopyNaming naming{watch.nameTemplate, watch.dateFolders, {}};
    if (!m_import.importWatched(ready, watch.copy ? watch.destination : QString{}, naming, *edit, *metadata))
        return;
    for (const auto &path : std::as_const(ready)) {
        state.handled.insert(path);
        state.pending.remove(path);
    }
    m_running.reset();
    if (watch.copy)
        m_running = Running{watch.id, ready};
}

void WatchFolders::updateTimer() {
    if (m_folders.isEmpty() || m_pollMs <= 0)
        m_timer.stop();
    else {
        m_timer.setInterval(m_pollMs);
        if (!m_timer.isActive())
            m_timer.start();
    }
}
