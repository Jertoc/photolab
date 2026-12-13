#pragma once

#include "imaging/perspective.h"

#include <QColor>
#include <QImage>
#include <QList>
#include <QPointF>
#include <cmath>

// The marked architecture fixture (issue #17 slice 3): an upright facade, with a grid of windows and
// a colored landmark at each corner, photographed tilted, so that correction brings it upright. The
// photo is drawn from the scene directly, each pixel showing the scene point correction moves it to.
struct ArchitectureFixture {
    QImage photo;
    PhotoWarp correction;
    // Where the facade's corners are in the scene, upright: top left, top right, bottom left,
    // bottom right, and in the photo.
    QList<QPointF> sceneCorners;
    QList<QPointF> photoCorners;
    // The landmarks' colors, in the same order.
    QList<QColor> colors;
    // The facade's left and right edges, upright, then its top and bottom, level, as drawn on the
    // photo.
    QList<GuideLine> guides;
};

inline ArchitectureFixture architectureFixture(QSize size, PhotoWarp correction) {
    ArchitectureFixture fixture;
    fixture.correction = correction;
    const double w = size.width(), h = size.height();
    const double left = 0.3 * w, right = 0.7 * w, top = 0.2 * h, bottom = 0.8 * h;
    fixture.sceneCorners = {{left, top}, {right, top}, {left, bottom}, {right, bottom}};
    fixture.colors = {QColor(255, 0, 0), QColor(0, 255, 0), QColor(0, 0, 255), QColor(255, 255, 0)};
    const double radius = std::max(3.0, 0.012 * std::min(w, h));
    const auto scene = [&](QPointF p) {
        for (int i = 0; i < 4; ++i)
            if (std::hypot(p.x() - fixture.sceneCorners[i].x(), p.y() - fixture.sceneCorners[i].y()) <= radius)
                return fixture.colors[i];
        if (p.x() >= left && p.x() <= right && p.y() >= top && p.y() <= bottom) {
            // Windows on a grid of five by six.
            const double u = (p.x() - left) / (right - left) * 5, v = (p.y() - top) / (bottom - top) * 6;
            const double fu = u - std::floor(u), fv = v - std::floor(v);
            return fu > 0.3 && fu < 0.7 && fv > 0.25 && fv < 0.75 ? QColor(40, 50, 70) : QColor(170, 160, 150);
        }
        return p.y() < 0.85 * h ? QColor(150, 190, 230) : QColor(80, 90, 70);
    };
    fixture.photo = QImage(size, QImage::Format_RGB32);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x) {
            // Four samples a pixel, so edges are smooth as a photo's.
            int r = 0, g = 0, b = 0;
            for (const double dy : {0.25, 0.75})
                for (const double dx : {0.25, 0.75}) {
                    const QColor c = scene(warpPoint(QPointF(x + dx, y + dy), QSizeF(size), correction));
                    r += c.red();
                    g += c.green();
                    b += c.blue();
                }
            fixture.photo.setPixel(x, y, qRgb(r / 4, g / 4, b / 4));
        }
    const auto inPhoto = [&](QPointF p) { return *unwarpPoint(p, QSizeF(size), correction); };
    for (const QPointF corner : fixture.sceneCorners)
        fixture.photoCorners << inPhoto(corner);
    // Along the facade's edges, short of the landmarks, as someone would draw them.
    const double inset = 0.05 * h;
    fixture.guides = {{inPhoto({left, top + inset}), inPhoto({left, bottom - inset}), true},
                      {inPhoto({right, top + inset}), inPhoto({right, bottom - inset}), true},
                      {inPhoto({left + inset, top}), inPhoto({right - inset, top}), false},
                      {inPhoto({left + inset, bottom}), inPhoto({right - inset, bottom}), false}};
    return fixture;
}

// The center of the pixels near color, or (-1, -1) when there are none.
inline QPointF colorCentroid(const QImage &image, const QColor &color) {
    double sx = 0, sy = 0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (std::abs(c.red() - color.red()) < 60 && std::abs(c.green() - color.green()) < 60 &&
                std::abs(c.blue() - color.blue()) < 60) {
                sx += x + 0.5;
                sy += y + 0.5;
                ++count;
            }
        }
    return count ? QPointF(sx / count, sy / count) : QPointF(-1, -1);
}
