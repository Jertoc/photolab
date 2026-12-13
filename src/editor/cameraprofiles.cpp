#include "cameraprofiles.h"

#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <algorithm>

CameraProfiles::CameraProfiles(QObject *parent) : QObject(parent) {}

void CameraProfiles::reload() {
    if (m_loading) {
        m_reloadAgain = true;
        return;
    }
    m_loading = true;
    auto *watcher = new QFutureWatcher<QList<StoredCameraProfile>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const QList<StoredCameraProfile> profiles = watcher->result();
        watcher->deleteLater();
        m_loading = false;
        // Only a change is announced, so an empty store at startup is silent.
        const auto same = [](const StoredCameraProfile &a, const StoredCameraProfile &b) {
            return a.id == b.id && a.name == b.name && a.kind == b.kind && a.cameraModel == b.cameraModel;
        };
        // A read begun before a change is stale: the read after it decides.
        if (m_reloadAgain) {
            m_reloadAgain = false;
            reload();
            return;
        }
        if (!std::equal(profiles.cbegin(), profiles.cend(), m_profiles.cbegin(), m_profiles.cend(), same)) {
            m_profiles = profiles;
            emit listChanged();
        }
    });
    watcher->setFuture(QtConcurrent::run([store = cameraProfileStorePath()] { return storedCameraProfiles(store); }));
}

bool CameraProfiles::add(const QUrl &url) {
    if (m_adding)
        return false;
    if (!url.isLocalFile()) {
        emit added(Added::NotProfile, {});
        return true;
    }
    m_adding = true;
    emit addingChanged();
    auto *watcher = new QFutureWatcher<CameraProfileImport>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const CameraProfileImport result = watcher->result();
        watcher->deleteLater();
        m_adding = false;
        emit addingChanged();
        const Added outcome = result.status == ProfileStatus::Read
                                  ? (result.failedToWrite ? Added::NotSaved : Added::Added)
                              : result.status == ProfileStatus::Malformed   ? Added::Damaged
                              : result.status == ProfileStatus::Unsupported ? Added::Unsupported
                                                                            : Added::NotProfile;
        // Listed at once, so the picker can show it as soon as it's chosen; the reload confirms it.
        if (outcome == Added::Added && std::none_of(m_profiles.cbegin(), m_profiles.cend(), [&](const auto &p) {
                return p.id == result.profile.id;
            })) {
            const auto at = std::find_if(m_profiles.begin(), m_profiles.end(), [&](const StoredCameraProfile &p) {
                const int order = QString::localeAwareCompare(result.profile.name, p.name);
                return order != 0 ? order < 0 : result.profile.id < p.id;
            });
            m_profiles.insert(at, result.profile);
            emit listChanged();
        }
        emit added(outcome, result.profile);
        if (result.status == ProfileStatus::Read)
            reload();
    });
    watcher->setFuture(QtConcurrent::run([path = url.toLocalFile(), store = cameraProfileStorePath()] {
        return importCameraProfile(path, store);
    }));
    return true;
}

bool CameraProfiles::remove(const QString &id) {
    if (m_adding || !removeCameraProfile(id, cameraProfileStorePath()))
        return false;
    const auto gone = std::remove_if(m_profiles.begin(), m_profiles.end(), [&](const StoredCameraProfile &item) { return item.id == id; });
    if (gone != m_profiles.end()) {
        m_profiles.erase(gone, m_profiles.end());
        emit listChanged();
    }
    reload();
    return true;
}
