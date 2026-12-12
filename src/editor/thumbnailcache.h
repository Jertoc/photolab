#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

class PhotoLibrary;

// Filmstrip and grid thumbnails for the library's photos, kept in a cache with a budget in KiB.
// Views request a photo's key (PhotoLibrary::Photo::key) while it is on screen and release it
// afterwards; only demanded keys are loaded or cached. One worker decodes at a time, and only while canStart allows it. A result from
// an earlier catalog generation, or for a photo nobody wants any more, is dropped.
class ThumbnailCache : public QObject {
    Q_OBJECT
public:
    ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                   std::function<bool()> canStart, qsizetype budgetKiB);

    // The bounds every thumbnail is scaled to fit.
    static QSize bounds();

    // The cached thumbnail, or a null image.
    QImage image(const QString &key) const;
    bool contains(const QString &key) const { return m_images.contains(key); }
    bool demanded(const QString &key) const { return m_demand.contains(key); }
    bool loading() const { return !m_loading.isEmpty(); }

    // Adds one demand for key. selectedPreview, when not null, is the selected photo's preview and
    // is scaled down instead of decoding the file again.
    void request(const QString &key, const QImage &selectedPreview = {});
    // Removes one demand; the last one also drops queued work for key.
    void release(const QString &key);
    // Caches a thumbnail scaled from preview, but only if key is demanded and not cached yet.
    void offer(const QString &key, const QImage &preview);
    // Forgets the cached thumbnail, for example after the file changed.
    void remove(const QString &key) { m_images.remove(key); }
    // Forgets every thumbnail, demand and queued key, for a new catalog.
    void clear();
    // Starts the next queued thumbnail if no worker is running and canStart allows it.
    void loadNext();

signals:
    void thumbnailChanged(const QString &key);

private:
    void insert(const QString &key, QImage image);

    const PhotoLibrary &m_library;
    std::function<QString()> m_catalogPath;
    std::function<bool()> m_canStart;
    QCache<QString, QImage> m_images;
    QHash<QString, int> m_demand;
    QStringList m_queue;
    QString m_loading;
    int m_loadingGeneration = 0;
};
