#pragma once

#include <QImage>
#include <QSize>
#include <QString>

class QFileInfo;
struct Fingerprint;
struct OfflinePreview;

// Checks and caches of a photo's original file, shared by the editor's workers. Safe on any thread.

// The bounds of the selected photo's editable preview. Import scales its first photo to the same
// bounds, so that photo opens without another read.
inline constexpr QSize previewBounds(1280, 1280);

// Scales image down to fit bounds; a smaller image is returned unchanged.
QImage resizedPreview(const QImage &image, const QSize &bounds);

// Saves the offline preview and records the stamp of the bytes the fingerprint came from.
void saveVerifiedOriginal(const QString &catalog, const QString &id, const Fingerprint &fingerprint,
                          const QImage &image);

// Fingerprints source and saves its offline preview, unless source changed since it was read.
void cacheOriginal(const QString &catalog, const QString &id, const QFileInfo &source, const QImage &image);

// Whether the photo's file still matches its saved fingerprint. See fingerprintcache.h.
bool sourceMatches(const QString &catalog, const QString &id, const OfflinePreview &cached,
                   const QFileInfo &source);
