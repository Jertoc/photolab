#pragma once

#include "editor/backend.h"

#include <QQuickImageProvider>

class PhotoProvider : public QQuickImageProvider {
public:
    explicit PhotoProvider(const Backend &backend) : QQuickImageProvider(Image), m_backend(backend) {}

    QImage requestImage(const QString &id, QSize *size, const QSize &) override {
        // Images are asked for after the render they show (issue #244): never wait for a later one.
        const auto shown = m_backend.shownRendersOnly();
        QImage image;
        if (id.startsWith("thumb/")) {
            bool valid;
            const int index = id.section('/', 1, 1).toInt(&valid);
            if (valid)
                image = m_backend.thumbnail(index);
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("compare/")) {
            bool valid;
            const int slot = id.section('/', 1, 1).toInt(&valid);
            if (valid)
                image = m_backend.comparePreview(slot);
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("side/")) {
            image = m_backend.sidePreview();
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("detail/")) {
            image = m_backend.detailImage();
        } else if (id.startsWith("original/")) {
            image = m_backend.originalPreview();
        } else if (id.startsWith("clipping/")) {
            image = m_backend.clippingImage();
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("spots/") || id.startsWith("detailspots/")) {
            // spots/<threshold>/<revision>, detailspots/<threshold>/<detail revision>/<overlay revision>.
            // Within shownRendersOnly, the 1:1 view is made on a worker (issue #273).
            const int threshold = id.section('/', 1, 1).toInt();
            image = id.startsWith("spots/") ? m_backend.spotView(threshold) : m_backend.detailSpotView(threshold);
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("mask/")) {
            // mask/<index>/<revision>/<overlay revision>: a range mask's maskBase is made on a worker.
            image = m_backend.maskOverlay(id.section('/', 1, 1).toInt());
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("depth/")) {
            // depth/<revision>: lens blur's depth map, as Visualize depth shows it (issue #25).
            image = m_backend.depthView();
            if (image.isNull()) {
                image = QImage(1, 1, QImage::Format_ARGB32);
                image.fill(Qt::transparent);
            }
        } else if (id.startsWith("crop/")) {
            image = m_backend.cropPreview();
        } else {
            image = m_backend.preview();
        }
        if (size)
            *size = image.size();
        return image;
    }

private:
    const Backend &m_backend;
};
