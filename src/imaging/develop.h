#pragma once

#include "adjustments.h"

#include <QImage>

QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);
// With highBitDepth the result is 16-bit RGBA64 (issue #12), for a 16-bit export; else 8-bit ARGB32,
// as the editor's preview and an 8-bit export use. Effects keep the depth they're given.
QImage developBasePhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);
QImage applyEffects(QImage image, const Adjustments &edits);
QImage developPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);
