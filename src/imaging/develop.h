#pragma once

#include "adjustments.h"

#include <QImage>

QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);
QImage developBasePhoto(const QImage &source, const Adjustments &edits);
QImage applyEffects(QImage image, const Adjustments &edits);
QImage developPhoto(const QImage &source, const Adjustments &edits);
