#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <atomic>
#include <functional>
#include <memory>

#include "imaging/adjustments.h"

class PhotoLibrary;

// Filmstrip and grid thumbnails for the library's photos, kept in a cache with a budget in KiB.
// Views request a photo's key (PhotoLibrary::Photo::key) while it is on screen and release it
// afterwards; only demanded keys are loaded or cached. A small pool of workers of its own decodes
// several at once (issue #244), and only while canStart allows new ones. A result from an earlier
// catalog generation, or for a photo nobody wants any more, is dropped; a worker whose photo is no
// longer wanted stops before decoding or developing it.
//
// A thumbnail shows the photo as edited. An unedited photo is decoded small (a JPEG scaled while
// reading), and an unedited RAW shows its embedded preview when it has one large enough (maintainer
// decision on issue #244), else LibRaw's half-size develop. Once a photo has edits, its thumbnail is
// Photo Lab's develop of them (as the compare pair renders), made again whenever the edits change
// (editsChanged) and back to the embedded preview when they are reset.
class ThumbnailCache : public QObject {
    Q_OBJECT
public:
    ThumbnailCache(const PhotoLibrary &library, std::function<QString()> catalogPath,
                   std::function<bool()> canStart, qsizetype budgetKiB, int workers = defaultWorkers());
    ~ThumbnailCache() override;

    // The bounds every thumbnail is scaled to fit.
    static QSize bounds();
    // Workers for this machine: half its cores, from one to four.
    static int defaultWorkers();

    // The cached thumbnail, or a null image.
    QImage image(const QString &key) const;
    bool contains(const QString &key) const { return m_images.contains(key); }
    bool demanded(const QString &key) const { return m_demand.contains(key); }
    bool loading() const { return !m_loading.isEmpty(); }

    // Adds one demand for key. selectedPreview, when not null, is the selected photo's preview and
    // is scaled down instead of decoding the file again, if the photo is unedited and not a RAW.
    void request(const QString &key, const QImage &selectedPreview = {});
    // Removes one demand; the last one also drops queued work for key and stops its worker.
    void release(const QString &key);
    // Caches a thumbnail scaled from preview, but only if key is demanded and not cached yet, and the
    // photo is unedited and not a RAW (whose unedited thumbnail is its embedded preview).
    void offer(const QString &key, const QImage &preview);
    // Forgets the cached thumbnail, for example after the file changed.
    void remove(const QString &key) { m_images.remove(key); }
    // The photo's edits may have changed: a thumbnail rendered from other edits is made again (kept
    // on screen until the new one is ready) if demanded, otherwise forgotten.
    void editsChanged(const QString &key);
    // Forgets every thumbnail, demand and queued key, for a new catalog.
    void clear();
    // Starts queued thumbnails while workers are free and canStart allows it.
    void loadNext();

signals:
    void thumbnailChanged(const QString &key);

private:
    struct Entry {
        QImage image;
        // The edits the thumbnail shows.
        Adjustments edits;
    };
    struct Loading {
        int generation = 0;
        std::shared_ptr<std::atomic<bool>> cancelled;
        // Asked for again under a later generation while this one ran.
        bool requestedAgain = false;
    };
    void insert(const QString &key, QImage image, const Adjustments &edits);
    // Whether the cached thumbnail shows other edits than the photo has now.
    bool stale(const QString &key) const;
    void cancelAll();

    const PhotoLibrary &m_library;
    std::function<QString()> m_catalogPath;
    std::function<bool()> m_canStart;
    QCache<QString, Entry> m_images;
    QHash<QString, int> m_demand;
    QStringList m_queue;
    QHash<QString, Loading> m_loading;
    int m_workers = 1;
    // Declared last, so it is destroyed (waiting for its running workers) first.
    QThreadPool m_pool;
};
