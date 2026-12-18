#pragma once

#include <QImage>
#include <QSize>
#include <QString>

class QFileInfo;
struct ProfileRead;
struct Fingerprint;
struct OfflinePreview;

// Checks and caches of a photo's original file, shared by the editor's workers. Safe on any thread.

// The bounds of the selected photo's editable preview. Import scales its first photo to the same
// bounds, so that photo opens without another read.
inline constexpr QSize previewBounds(1280, 1280);

// Scales image down to fit bounds; a smaller image is returned unchanged.
QImage resizedPreview(const QImage &image, const QSize &bounds);

// The photo at path decoded for the editable preview, already fitted to previewBounds, and the size
// readPhoto would decode it at (fullSize). expected is the photo's cataloged size, or invalid for one
// not cataloged yet. A photo Qt reads is decoded scaled while reading where its format allows (a JPEG,
// issue #244), so a large one opens without decoding every pixel; a RAW develops whole, through profile
// when given. Import, the main preview, the compare pair, the side pane, an accepted changed original,
// and a relinked one all read through here, so they match pixel for pixel. Null image when it can't be
// read.
struct PreviewSource {
    QImage image;
    QSize fullSize;
};
PreviewSource readPreviewSource(const QString &path, bool oriented, const QSize &expected,
                                const ProfileRead *profile = nullptr);

// Saves the offline preview and records the stamp of the bytes the fingerprint came from.
void saveVerifiedOriginal(const QString &catalog, const QString &id, const Fingerprint &fingerprint,
                          const QImage &image);

// Fingerprints source and saves its offline preview, unless source changed since it was read.
void cacheOriginal(const QString &catalog, const QString &id, const QFileInfo &source, const QImage &image);

// Whether the photo's file still matches its saved fingerprint. See fingerprintcache.h.
bool sourceMatches(const QString &catalog, const QString &id, const OfflinePreview &cached,
                   const QFileInfo &source);
