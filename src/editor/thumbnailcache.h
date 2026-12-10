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
// Views request a path while it is on screen and release it afterwards; only demanded paths are
// loaded or cached. One worker decodes at a time, and only while canStart allows it. A result from
// an earlier catalog generation, or for a path nobody wants any more, is dropped.
class ThumbnailCache : public QObject {
    Q_OBJECT
public:
    ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                   std::function<bool()> canStart, qsizetype budgetKiB);

    // The bounds every thumbnail is scaled to fit.
    static QSize bounds();

    // The cached thumbnail, or a null image.
    QImage image(const QString &path) const;
    bool contains(const QString &path) const { return m_images.contains(path); }
    bool demanded(const QString &path) const { return m_demand.contains(path); }
    bool loading() const { return !m_loading.isEmpty(); }

    // Adds one demand for path. selectedPreview, when not null, is the selected photo's preview and
    // is scaled down instead of decoding the file again.
    void request(const QString &path, const QImage &selectedPreview = {});
    // Removes one demand; the last one also drops queued work for path.
    void release(const QString &path);
    // Caches a thumbnail scaled from preview, but only if path is demanded and not cached yet.
    void offer(const QString &path, const QImage &preview);
    // Forgets the cached thumbnail, for example after the file changed.
    void remove(const QString &path) { m_images.remove(path); }
    // Forgets every thumbnail, demand and queued path, for a new catalog.
    void clear();
    // Starts the next queued thumbnail if no worker is running and canStart allows it.
    void loadNext();

signals:
    void thumbnailChanged(const QString &path);

private:
    void insert(const QString &path, QImage image);

    const PhotoLibrary &m_library;
    std::function<QString()> m_catalogPath;
    std::function<bool()> m_canStart;
    QCache<QString, QImage> m_images;
    QHash<QString, int> m_demand;
    QStringList m_queue;
    QString m_loading;
    int m_loadingGeneration = 0;
};
