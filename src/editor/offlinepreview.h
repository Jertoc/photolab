#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

#include "fingerprintcache.h"

struct OfflinePreview {
    QByteArray fingerprint;
    QImage image;
    // The original's status when it last matched the fingerprint. It lives in a `.verified` file
    // beside the record, so records written before it existed still load and need one full hash.
    FileStamp verified = {};
    // Whether the record holds a preview, rather than only the fingerprint of an evicted one; set
    // also when its pixels weren't asked for.
    bool hasPreview = false;
};

// The photo's record. Without withImage, the preview's pixels aren't decoded (image stays null), for a
// check of the original that needs only the fingerprint and stamp; a preview whose header is valid but
// whose pixels are damaged then still gives its fingerprint, where a read with the image gives none.
OfflinePreview readOfflinePreview(const QString &catalog, const QString &id, bool withImage = true);
void saveOfflinePreview(const QString &catalog, const QString &id, const OfflinePreview &preview);
void saveVerifiedStamp(const QString &catalog, const QString &id, const Fingerprint &fingerprint);
void pruneOfflinePreviews(const QString &catalog);
// Gives the photo `to` the records of `from` as they are, an evicted digest-only record included, so
// a virtual copy (issue #16) checks the shared file against the same fingerprint. Returns whether
// `from` had a fingerprint and `to` now has the same.
bool copyOfflinePreview(const QString &catalog, const QString &from, const QString &to);
