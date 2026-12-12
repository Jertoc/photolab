#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include "imaging/adjustments.h"

// A library photo to render at preview size with some edits, off the UI thread: the original when it
// matches its fingerprint, otherwise the offline preview. The compare pair and the side pane share it.
struct StoredPreviewSource {
    QString path;
    QString id;
    QSize size;
    Adjustments edits;
    bool oriented = false;
};
QImage renderStoredPreview(const QString &catalog, const StoredPreviewSource &photo);

// The main preview's steps (develop, crop, effects) on a decoded preview-size image, so a pane and the
// edited photo match pixel for pixel for one recipe. Null for a null image.
QImage developPreview(const QImage &decoded, const QSize &size, const Adjustments &edits);
