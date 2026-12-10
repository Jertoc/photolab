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
};

OfflinePreview readOfflinePreview(const QString &catalog, const QString &id);
void saveOfflinePreview(const QString &catalog, const QString &id, const OfflinePreview &preview);
void saveVerifiedStamp(const QString &catalog, const QString &id, const Fingerprint &fingerprint);
void pruneOfflinePreviews(const QString &catalog);
