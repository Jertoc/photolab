#include "thumbnailcache.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <utility>

#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "profilestore.h"
#include "originalcheck.h"
#include "photolibrary.h"

ThumbnailCache::ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                               std::function<bool()> canStart, qsizetype budgetKiB)
    : m_library(library), m_catalogPath(std::move(catalogPath)), m_canStart(std::move(canStart)),
      m_images(budgetKiB) {}

QSize ThumbnailCache::bounds() {
    return QSize(136, 88);
}

QImage ThumbnailCache::image(const QString &key) const {
    const auto *image = m_images.object(key);
    return image ? *image : QImage();
}

void ThumbnailCache::request(const QString &key, const QImage &selectedPreview) {
    if (m_library.rowForKey(key) < 0)
        return;
    ++m_demand[key];
    if (m_images.contains(key))
        return;
    if (!selectedPreview.isNull()) {
        insert(key, resizedPreview(selectedPreview, bounds()));
        return;
    }
    if ((m_loading != key || m_loadingGeneration != m_library.generation()) && !m_queue.contains(key))
        m_queue.append(key);
    loadNext();
}

void ThumbnailCache::release(const QString &key) {
    auto demand = m_demand.find(key);
    if (demand == m_demand.end())
        return;
    if (--demand.value() == 0) {
        m_demand.erase(demand);
        m_queue.removeAll(key);
    }
}

void ThumbnailCache::offer(const QString &key, const QImage &preview) {
    if (preview.isNull() || !m_demand.contains(key) || m_images.contains(key))
        return;
    insert(key, resizedPreview(preview, bounds()));
}

void ThumbnailCache::clear() {
    m_images.clear();
    m_demand.clear();
    m_queue.clear();
}

void ThumbnailCache::insert(const QString &key, QImage image) {
    if (image.isNull())
        return;
    const qsizetype kibibytes = (image.sizeInBytes() + 1023) / 1024;
    if (m_images.insert(key, new QImage(std::move(image)), kibibytes)) {
        m_queue.removeAll(key);
        emit thumbnailChanged(key);
    }
}

void ThumbnailCache::loadNext() {
    if (!m_canStart() || !m_loading.isEmpty() || m_queue.isEmpty())
        return;

    const QString key = m_queue.takeFirst();
    const int row = m_library.rowForKey(key);
    if (row < 0)
        return;
    m_loading = key;
    m_loadingGeneration = m_library.generation();
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, key, generation = m_loadingGeneration] {
        const QImage image = watcher->result();
        watcher->deleteLater();
        m_loading.clear();
        if (generation == m_library.generation() && m_demand.contains(key) && !m_images.contains(key))
            insert(key, image);
        loadNext();
    });
    const auto &photo = m_library.photo(row);
    watcher->setFuture(QtConcurrent::run([path = photo.path, expectedSize = photo.size, oriented = photo.pngExifOrientation,
                                          id = photo.id, catalog = m_catalogPath()] {
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path, oriented);
        // Its camera, so pasting a camera profile onto shown photos needn't read them on the GUI thread.
        cachedCameraModel(path);
        const auto cached = readOfflinePreview(catalog, id);
        const bool matches = sourceMatches(catalog, id, cached, source);
        if (image.size() == expectedSize && matches && sameFileVersion(source, QFileInfo(path)))
            return resizedPreview(image, bounds());
        return resizedPreview(cached.image, bounds());
    }));
}
