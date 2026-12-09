#pragma once

#include <QObject>
#include <QVector>
#include <QFutureWatcher>
#include <QUuid>

class DuplicateFinder : public QObject {
    Q_OBJECT
    
    // Duplicate policy flags - stored as int, can be Q_ENUM in C++ 17 with QMetaType
public:
    enum Policy {
        SkipAll = 0,   // Never import duplicates (default)
        KeepBoth = 1,  // Always import, even if duplicate exists
        Ask = 2        // Show dialog for each potential duplicate (not implemented yet)
    };
    
signals:
    void hashComputed(quint64 hash);
    void duplicateFound(const QString& path1, const QString& path2);
    void duplicateSkipped(const QString& skippedPath, const QString& existingPath);
    
public slots:
    DuplicateFinder(QObject *parent = nullptr) : QObject(parent), m_hashCache() {}
    
    // Compute hash for a photo - uses perceptual hash (64-bit average hash)
    quint64 computeHash(const QImage &image);
    
    // Check if an image is similar to any in cache, return path of duplicate or empty string
    QString findDuplicate(const QImage &image, const QSet<QUuid> &existingIds, 
                         QSet<QString>& existingPaths, DuplicateFinder::Policy policy);
    
    // Clear hash cache (used when import batch completes)
    void clearCache();
    
    // Add path to cache (called during batch processing)
    void addPathToCache(const QString &path);
    
    // Check if path exists in current import batch (prevent duplicate imports within same batch)
    bool isInBatch(const QString &path) const { return m_batch.contains(path); }

private:
    QVector<quint64> m_hashCache;  // Maps hash -> existing file paths
    QSet<QString> m_hashToPaths;   // Maps hash value -> list of matching paths
    
    static constexpr int CACHE_SIZE = 256;
    mutable QReadWriteLock m_lock;
    
    mutable QVector<QImage> m_batchImages;
    mutable QSet<QString> m_batch;
};
