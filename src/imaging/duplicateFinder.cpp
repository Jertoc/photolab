#include "duplicateFinder.hpp"
#include <QImage>
#include <QDir>
#include <QUuid>

DuplicateFinder::DuplicateFinder(QObject *parent) : QObject(parent) {
    m_hashCache.clear();
    m_hashToPaths.clear();
    m_batchImages.clear();
}

quint64 DuplicateFinder::computeHash(const QImage &image) {
    if (image.isNull()) {
        return 0;
    }
    
    // Resize to a small thumbnail for hashing (fast processing)
    const int hashSize = 32;
    QImage thumb = image.scaled(hashSize, hashSize, Qt::IgnoreAspectRatio);
    
    // Convert to grayscale and blur slightly to make it robust against compression artifacts
    QImage gray = thumb.grayscale();
    QImage blurred = gray.smoothed(2);
    
    // Average hash computation
    int width = blurred.width() / 4;
    int height = blurred.height() / 2;
    quint64 hash = 0;
    
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uchar sum = 0;
            // Sample a small neighborhood of pixels and compute average
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    sum += blurred.pixel(x + dx, y + dy);
                }
            }
            
            // If pixel is brighter than average, set bit
            if ((sum / 9) > 128) {
                hash |= (quint64)1 << ((y * width + x) % 64);
            }
        }
    }
    
    return hash;
}

void DuplicateFinder::addPathToCache(const QString &path) {
    QImage image = readPhoto(path);
    if (!image.isNull()) {
        quint64 hash = computeHash(image);
        
        // Use atomic-style locking for thread safety in multi-threaded context
        QReadWriteLock::Locker locker(m_lock);
        
        // Simple approach: store path with its hash (for small catalogs this is fine)
        // For larger catalogs, we'd want a more sophisticated data structure
        
        m_hashCache.append(hash);
    }
}

QString DuplicateFinder::findDuplicate(const QImage &image, const QSet<QUuid> &existingIds, 
                                       QSet<QString>& existingPaths, DuplicateFinder::Policy policy) {
    quint64 imageHash = computeHash(image);
    
    // Simple hash comparison (exact match check first - faster)
    for (const auto &path : existingPaths) {
        QImage existingImage = readPhoto(path);
        if (!existingImage.isNull()) {
            quint64 existingHash = computeHash(existingImage);
            
            // Exact hash match means likely duplicate (compression might change it slightly)
            if (imageHash == existingHash) {
                return path;
            }
            
            // Hash difference within tolerance for perceptual duplicates
            // This is a simplified check - proper pHash would use bit manipulation
            const int hashDiffThreshold = 20; // ~15% difference tolerance
            
            quint64 xorResult = imageHash ^ existingHash;
            int diffCount = __builtin_popcountll(xorResult);
            
            if (diffCount < hashDiffThreshold) {
                return path;
            }
        }
    }
    
    // Not a duplicate - can be imported
    return QString();
}

void DuplicateFinder::clearCache() {
    QReadWriteLock::Locker locker(m_lock);
    m_hashCache.clear();
    m_hashToPaths.clear();
    m_batchImages.clear();
    m_batch.clear();
}

bool DuplicateFinder::isInBatch(const QString &path) const {
    return m_batch.contains(path);
}
