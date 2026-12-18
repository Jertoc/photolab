#include "thumbnailcache.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QThread>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "profilestore.h"
#include "storedpreview.h"

namespace {
const Adjustments &unedited() {
    static const Adjustments none;
    return none;
}

bool isRaw(const QString &path) {
    return rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower());
}

struct Job {
    QString path;
    QString id;
    QSize size;
    bool oriented = false;
    Adjustments edits;
    QString catalog;
};

// The thumbnail of job's photo, off the GUI thread; null when cancelled. An original that is offline or
// no longer matches its fingerprint shows its saved preview, developed with the edits.
QImage renderThumbnail(const Job &job, const std::atomic<bool> &cancelled) {
    if (cancelled.load())
        return {};
    const QSize bounds = ThumbnailCache::bounds();
    const bool edited = !(job.edits == unedited());
    const auto saved = [&] {
        const QImage preview = readOfflinePreview(job.catalog, job.id).image;
        return resizedPreview(edited ? developPreview(preview, job.size, job.edits) : preview, bounds);
    };
    QFileInfo source(job.path);
    source.stat();
    // Only the fingerprint and stamp: an unchanged original is trusted without reading it (issue #85).
    if (!sourceMatches(job.catalog, job.id, readOfflinePreview(job.catalog, job.id, false), source))
        return saved();
    if (cancelled.load())
        return {};
    // An edited thumbnail is developed from twice the pixels, so a crop still has some to spare.
    const int side = std::max(bounds.width(), bounds.height()) * (edited ? 2 : 1);
    // Through the photo's camera profile when its edits choose one in the store, as the preview does.
    const ChosenCameraProfile profile =
        edited && takesCameraProfile(job.path) ? chosenCameraProfile(job.edits.cameraProfile) : ChosenCameraProfile{};
    const ReducedPhoto read = readReducedPhoto(job.path, side, job.oriented, !edited, profile.get());
    // Its camera, so pasting a camera profile onto shown photos needn't read them on the GUI thread.
    cachedCameraModel(job.path);
    // A RAW's size is known only from a whole develop; its fingerprint already identifies it.
    if (read.image.isNull() || (read.fullSize.isValid() && read.fullSize != job.size) ||
        !sameFileVersion(source, QFileInfo(job.path)))
        return saved();
    if (cancelled.load())
        return {};
    return resizedPreview(edited ? developPreview(read.image, job.size, job.edits) : read.image, bounds);
}
}  // namespace

ThumbnailCache::ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                               std::function<bool()> canStart, qsizetype budgetKiB, int workers)
    : m_library(library), m_catalogPath(std::move(catalogPath)), m_canStart(std::move(canStart)),
      m_images(budgetKiB), m_workers(std::max(1, workers)) {
    m_pool.setMaxThreadCount(m_workers);
    m_pool.setObjectName(QStringLiteral("ThumbnailWorkers"));
}

ThumbnailCache::~ThumbnailCache() {
    // Running workers stop at their next check; the pool waits for them as it is destroyed.
    cancelAll();
}

QSize ThumbnailCache::bounds() {
    return QSize(136, 88);
}

int ThumbnailCache::defaultWorkers() {
    return std::clamp(QThread::idealThreadCount() / 2, 1, 4);
}

QImage ThumbnailCache::image(const QString &key) const {
    const auto *entry = m_images.object(key);
    return entry ? entry->image : QImage();
}

bool ThumbnailCache::stale(const QString &key) const {
    const auto *entry = m_images.object(key);
    const int row = m_library.rowForKey(key);
    return entry && row >= 0 && !(entry->edits == m_library.photo(row).edits());
}

void ThumbnailCache::request(const QString &key, const QImage &selectedPreview) {
    const int row = m_library.rowForKey(key);
    if (row < 0)
        return;
    ++m_demand[key];
    if (m_images.contains(key) && !stale(key))
        return;
    const auto &photo = m_library.photo(row);
    if (!selectedPreview.isNull() && photo.edits() == unedited() && !isRaw(photo.path)) {
        insert(key, resizedPreview(selectedPreview, bounds()), unedited());
        return;
    }
    if (const auto loading = m_loading.find(key); loading != m_loading.end()) {
        // Being made: asked for again under a new catalog generation, it is made again when that
        // worker ends (one for the current generation is used as it is).
        if (loading->generation != m_library.generation())
            loading->requestedAgain = true;
    } else if (!m_queue.contains(key)) {
        m_queue.append(key);
    }
    loadNext();
}

void ThumbnailCache::release(const QString &key) {
    auto demand = m_demand.find(key);
    if (demand == m_demand.end())
        return;
    if (--demand.value() == 0) {
        m_demand.erase(demand);
        m_queue.removeAll(key);
        if (const auto loading = m_loading.constFind(key); loading != m_loading.cend())
            loading->cancelled->store(true);
    }
}

void ThumbnailCache::offer(const QString &key, const QImage &preview) {
    const int row = m_library.rowForKey(key);
    if (preview.isNull() || row < 0 || !m_demand.contains(key) || m_images.contains(key))
        return;
    const auto &photo = m_library.photo(row);
    if (!(photo.edits() == unedited()) || isRaw(photo.path))
        return;
    insert(key, resizedPreview(preview, bounds()), unedited());
}

void ThumbnailCache::editsChanged(const QString &key) {
    if (!stale(key))
        return;
    if (!m_demand.contains(key)) {
        m_images.remove(key);
        return;
    }
    // The old thumbnail stays on screen until the new one replaces it; a worker already making one
    // from older edits is let finish, and its result is checked again then.
    if (!m_loading.contains(key) && !m_queue.contains(key))
        m_queue.prepend(key);
    loadNext();
}

void ThumbnailCache::cancelAll() {
    for (const auto &loading : std::as_const(m_loading))
        loading.cancelled->store(true);
}

void ThumbnailCache::clear() {
    m_images.clear();
    m_demand.clear();
    m_queue.clear();
    cancelAll();
}

void ThumbnailCache::insert(const QString &key, QImage image, const Adjustments &edits) {
    if (image.isNull())
        return;
    const qsizetype kibibytes = (image.sizeInBytes() + 1023) / 1024;
    if (m_images.insert(key, new Entry{std::move(image), edits}, kibibytes)) {
        m_queue.removeAll(key);
        emit thumbnailChanged(key);
    }
}

void ThumbnailCache::loadNext() {
    while (m_loading.size() < m_workers && !m_queue.isEmpty() && m_canStart()) {
        const QString key = m_queue.takeFirst();
        const int row = m_library.rowForKey(key);
        // A key already being made waits for it: its worker's end queues it again if needed.
        if (row < 0 || m_loading.contains(key))
            continue;
        const auto &photo = m_library.photo(row);
        const Loading loading{m_library.generation(), std::make_shared<std::atomic<bool>>(false)};
        m_loading.insert(key, loading);
        Job job{photo.path, photo.id, photo.size, photo.pngExifOrientation, photo.edits(), m_catalogPath()};
        auto *watcher = new QFutureWatcher<QImage>(this);
        connect(watcher, &QFutureWatcherBase::finished, this,
                [this, watcher, key, loading, edits = job.edits] {
            const QImage image = watcher->result();
            watcher->deleteLater();
            const bool requestedAgain = m_loading.value(key).requestedAgain;
            m_loading.remove(key);
            const bool current = loading.generation == m_library.generation();
            const bool wanted = m_library.rowForKey(key) >= 0 && m_demand.contains(key) &&
                                (!m_images.contains(key) || stale(key));
            if (wanted && current && !loading.cancelled->load()) {
                // Edited again while this one was made: dropped, even when null, and made again from the
                // photo's edits now. (stale can't tell: it compares with what is cached, if anything.)
                if (!(edits == m_library.photo(m_library.rowForKey(key)).edits())) {
                    if (!m_queue.contains(key))
                        m_queue.prepend(key);
                } else {
                    // A photo that can't be read shows what it showed before, and isn't tried again and again.
                    insert(key, image, edits);
                }
            } else if (wanted && (current || requestedAgain) && !m_queue.contains(key)) {
                // Stopped when it was released but wanted again since, or asked for again under a new
                // catalog generation while it ran. A result from an earlier generation is otherwise
                // dropped, and its views ask again.
                m_queue.prepend(key);
            }
            loadNext();
        });
        watcher->setFuture(QtConcurrent::run(&m_pool, [job = std::move(job), cancelled = loading.cancelled] {
            return renderThumbnail(job, *cancelled);
        }));
    }
}
