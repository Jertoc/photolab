#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

struct OfflinePreview {
    QByteArray fingerprint;
    QImage image;
};

OfflinePreview readOfflinePreview(const QString &catalog, const QString &id);
void saveOfflinePreview(const QString &catalog, const QString &id, const OfflinePreview &preview);
void pruneOfflinePreviews(const QString &catalog);
