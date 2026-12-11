#include "thumbnailcache.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <utility>

#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"

ThumbnailCache::ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                               std::function<bool()> canStart, qsizetype budgetKiB)
    : m_library(library), m_catalogPath(std::move(catalogPath)), m_canStart(std::move(canStart)),
      m_images(budgetKiB) {}

QSize ThumbnailCache::bounds() {
    return QSize(136, 88);
}

QImage ThumbnailCache::image(const QString &path) const {
    const auto *image = m_images.object(path);
    return image ? *image : QImage();
}

void ThumbnailCache::request(const QString &path, const QImage &selectedPreview) {
    if (m_library.rowForPath(path) < 0)
        return;
    ++m_demand[path];
    if (m_images.contains(path))
        return;
    if (!selectedPreview.isNull()) {
        insert(path, resizedPreview(selectedPreview, bounds()));
        return;
    }
    if ((m_loading != path || m_loadingGeneration != m_library.generation()) && !m_queue.contains(path))
        m_queue.append(path);
    loadNext();
}

void ThumbnailCache::release(const QString &path) {
    auto demand = m_demand.find(path);
    if (demand == m_demand.end())
        return;
    if (--demand.value() == 0) {
        m_demand.erase(demand);
        m_queue.removeAll(path);
    }
}

void ThumbnailCache::offer(const QString &path, const QImage &preview) {
    if (preview.isNull() || !m_demand.contains(path) || m_images.contains(path))
        return;
    insert(path, resizedPreview(preview, bounds()));
}

void ThumbnailCache::clear() {
    m_images.clear();
    m_demand.clear();
    m_queue.clear();
}

void ThumbnailCache::insert(const QString &path, QImage image) {
    if (image.isNull())
        return;
    const qsizetype kibibytes = (image.sizeInBytes() + 1023) / 1024;
    if (m_images.insert(path, new QImage(std::move(image)), kibibytes)) {
        m_queue.removeAll(path);
        emit thumbnailChanged(path);
    }
}

void ThumbnailCache::loadNext() {
    if (!m_canStart() || !m_loading.isEmpty() || m_queue.isEmpty())
        return;

    const QString path = m_queue.takeFirst();
    const int row = m_library.rowForPath(path);
    if (row < 0)
        return;
    m_loading = path;
    m_loadingGeneration = m_library.generation();
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path, generation = m_loadingGeneration] {
        const QImage image = watcher->result();
        watcher->deleteLater();
        m_loading.clear();
        if (generation == m_library.generation() && m_demand.contains(path) && !m_images.contains(path))
            insert(path, image);
        loadNext();
    });
    const auto &photo = m_library.photo(row);
    watcher->setFuture(QtConcurrent::run([path, expectedSize = photo.size, oriented = photo.pngExifOrientation,
                                          id = photo.id, catalog = m_catalogPath()] {
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path, oriented);
        const auto cached = readOfflinePreview(catalog, id);
        const bool matches = sourceMatches(catalog, id, cached, source);
        if (image.size() == expectedSize && matches && sameFileVersion(source, QFileInfo(path)))
            return resizedPreview(image, bounds());
        return resizedPreview(cached.image, bounds());
    }));
}
