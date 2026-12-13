#include "looks.h"

#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <algorithm>

Looks::Looks(QObject *parent) : QObject(parent) {}

void Looks::reload() {
    if (m_loading) {
        m_reloadAgain = true;
        return;
    }
    m_loading = true;
    auto *watcher = new QFutureWatcher<QList<StoredLook>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const QList<StoredLook> looks = watcher->result();
        watcher->deleteLater();
        m_loading = false;
        // Only a change is announced, so an empty store at startup is silent.
        const auto same = [](const StoredLook &a, const StoredLook &b) {
            return a.id == b.id && a.name == b.name && a.size == b.size;
        };
        // A read begun before a change is stale: the read after it decides.
        if (m_reloadAgain) {
            m_reloadAgain = false;
            reload();
            return;
        }
        if (!std::equal(looks.cbegin(), looks.cend(), m_looks.cbegin(), m_looks.cend(), same)) {
            m_looks = looks;
            emit listChanged();
        }
    });
    watcher->setFuture(QtConcurrent::run([store = lookStorePath()] { return storedLooks(store); }));
}

bool Looks::add(const QUrl &url) {
    if (m_adding)
        return false;
    if (!url.isLocalFile()) {
        emit added(Added::NotLook, {});
        return true;
    }
    m_adding = true;
    emit addingChanged();
    auto *watcher = new QFutureWatcher<LookImport>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const LookImport result = watcher->result();
        watcher->deleteLater();
        m_adding = false;
        emit addingChanged();
        const Added outcome = result.status == CubeStatus::Read
                                  ? (result.failedToWrite ? Added::NotSaved : Added::Added)
                              : result.status == CubeStatus::Malformed   ? Added::Damaged
                              : result.status == CubeStatus::Unsupported ? Added::Unsupported
                                                                         : Added::NotLook;
        // Listed at once, so the picker can show it as soon as it's chosen; the reload confirms it.
        if (outcome == Added::Added &&
            std::none_of(m_looks.cbegin(), m_looks.cend(), [&](const auto &l) { return l.id == result.look.id; })) {
            const auto at = std::find_if(m_looks.begin(), m_looks.end(), [&](const StoredLook &l) {
                const int order = QString::localeAwareCompare(result.look.name, l.name);
                return order != 0 ? order < 0 : result.look.id < l.id;
            });
            m_looks.insert(at, result.look);
            emit listChanged();
        }
        emit added(outcome, result.look);
        if (result.status == CubeStatus::Read)
            reload();
    });
    watcher->setFuture(QtConcurrent::run([path = url.toLocalFile(), store = lookStorePath()] {
        return importLook(path, store);
    }));
    return true;
}

bool Looks::remove(const QString &id) {
    if (m_adding || !removeLook(id, lookStorePath()))
        return false;
    const auto gone = std::remove_if(m_looks.begin(), m_looks.end(), [&](const StoredLook &item) { return item.id == id; });
    if (gone != m_looks.end()) {
        m_looks.erase(gone, m_looks.end());
        emit listChanged();
    }
    reload();
    return true;
}
