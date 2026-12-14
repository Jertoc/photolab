#include "masks.h"

#include "bands.h"
#include "develop.h"
#include "pixels.h"

#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

namespace masks {

int localScale(Adjustments::Mask::Local local) {
    return local == Adjustments::Mask::LocalExposure ? 3 : 1;
}

Adjustments localEdits(const Adjustments &edits, const Adjustments::Mask &mask) {
    Adjustments result = edits;
    result.masks.clear();
    for (int l = 0; l < Adjustments::Mask::LocalCount; ++l) {
        const auto local = Adjustments::Mask::Local(l);
        const auto control = Adjustments::Mask::localControls[l];
        result.values[control] = std::clamp(edits.values[control] + mask.local[l] * localScale(local),
                                            Adjustments::minimum(control), Adjustments::maximum(control));
    }
    return result;
}

namespace {
double smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

// A mask's weight for an image of one size, with everything per pixel worked out once.
struct Weight {
    bool linear, invert;
    // Linear: t = (x - sx) * dx + (y - sy) * dy, scaled so it runs from 0 at start to 1 at end.
    double sx = 0, sy = 0, dx = 0, dy = 0;
    // Radial: the center, the axes' directions over their radii, and where the fade starts.
    double cx = 0, cy = 0, ux = 0, uy = 0, vx = 0, vy = 0, inner = 1;

    Weight(const Adjustments::Mask &mask, QSize size) : linear(mask.kind == Adjustments::Mask::Linear), invert(mask.invert) {
        const double w = size.width(), h = size.height();
        if (linear) {
            sx = mask.start.x() * w;
            sy = mask.start.y() * h;
            const double ex = mask.end.x() * w - sx, ey = mask.end.y() * h - sy;
            const double length = std::max(1e-12, ex * ex + ey * ey);
            dx = ex / length;
            dy = ey / length;
            return;
        }
        const double half = 0.5 * std::hypot(w, h);
        cx = mask.center.x() * w;
        cy = mask.center.y() * h;
        const double a = mask.angle * M_PI / 180, c = std::cos(a), s = std::sin(a);
        const double rx = std::max(1e-12, mask.radiusX * half), ry = std::max(1e-12, mask.radiusY * half);
        // The ellipse's x axis points along (c, s), clockwise on screen for a positive angle.
        ux = c / rx;
        uy = s / rx;
        vx = -s / ry;
        vy = c / ry;
        inner = 1 - mask.feather / double(Adjustments::Mask::MaxFeather);
    }

    double operator()(double x, double y) const {
        double weight;
        if (linear) {
            weight = 1 - smooth((x - sx) * dx + (y - sy) * dy);
        } else {
            const double px = x - cx, py = y - cy;
            const double u = px * ux + py * uy, v = px * vx + py * vy;
            const double r = std::sqrt(u * u + v * v);
            weight = r >= 1 ? 0 : r <= inner ? 1 : 1 - smooth((r - inner) / (1 - inner));
        }
        return invert ? 1 - weight : weight;
    }
};

template <typename P>
void blendPixels(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
                 const Weight &weight) {
    inBands(bounds.height(), [&](int first, int last) {
        for (int row = first; row < last; ++row) {
            const int y = bounds.top() + row;
            auto *out = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
            const auto *from = reinterpret_cast<const typename P::Pixel *>(base.constScanLine(y));
            const auto *in = reinterpret_cast<const typename P::Pixel *>(layer.constScanLine(y - origin.y()));
            for (int x = bounds.left(); x <= bounds.right(); ++x) {
                const double w = weight(x + 0.5, y + 0.5);
                if (w <= 0)
                    continue;
                const auto a = out[x], b = from[x], c = in[x - origin.x()];
                // The mask's change to the photo without masks, through its weight, on what earlier
                // masks left.
                const auto mix = [w](int now, int without, int with) {
                    return std::clamp(int(std::lround(now + (with - without) * w)), 0, P::max);
                };
                out[x] = P::make(mix(P::red(a), P::red(b), P::red(c)), mix(P::green(a), P::green(b), P::green(c)),
                                 mix(P::blue(a), P::blue(b), P::blue(c)), mix(P::alpha(a), P::alpha(b), P::alpha(c)));
            }
        }
    });
}

struct CachedLayer {
    LayerKey key;
    QImage layer;
};
thread_local bool cachingLayers = false;
QMutex cacheLock;
std::deque<CachedLayer> cache;
constexpr qint64 cacheBytes = 64ll * 1024 * 1024;
}  // namespace

double weightAt(const Adjustments::Mask &mask, QSize size, QPointF pixel) {
    return Weight(mask, size)(pixel.x(), pixel.y());
}

QRect reach(const Adjustments::Mask &mask, QSize size) {
    const QRect whole(QPoint(0, 0), size);
    if (size.isEmpty())
        return {};
    const double w = size.width(), h = size.height();
    double left, top, right, bottom;
    if (mask.kind == Adjustments::Mask::Linear) {
        // The photo's outline cut by the half-plane where the weight can be above 0: before end, or,
        // inverted, past start. g(p) > 0 there.
        const double sx = mask.start.x() * w, sy = mask.start.y() * h;
        const double ex = mask.end.x() * w - sx, ey = mask.end.y() * h - sy;
        const double length = ex * ex + ey * ey;
        const auto g = [&](QPointF p) {
            const double along = (p.x() - sx) * ex + (p.y() - sy) * ey;
            return mask.invert ? along : length - along;
        };
        const QPointF corners[4] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
        std::vector<QPointF> kept;
        for (int i = 0; i < 4; ++i) {
            const QPointF a = corners[i], b = corners[(i + 1) % 4];
            const double ga = g(a), gb = g(b);
            if (ga >= 0)
                kept.push_back(a);
            if ((ga >= 0) != (gb >= 0))
                kept.push_back(a + (b - a) * (ga / (ga - gb)));
        }
        if (kept.empty())
            return {};
        left = right = kept.front().x();
        top = bottom = kept.front().y();
        for (const QPointF p : kept) {
            left = std::min(left, p.x());
            right = std::max(right, p.x());
            top = std::min(top, p.y());
            bottom = std::max(bottom, p.y());
        }
    } else {
        if (mask.invert)
            return whole;
        const double half = 0.5 * std::hypot(w, h);
        const double a = mask.angle * M_PI / 180, c = std::cos(a), s = std::sin(a);
        const double rx = mask.radiusX * half, ry = mask.radiusY * half;
        const double hx = std::hypot(rx * c, ry * s), hy = std::hypot(rx * s, ry * c);
        const double cx = mask.center.x() * w, cy = mask.center.y() * h;
        left = cx - hx;
        right = cx + hx;
        top = cy - hy;
        bottom = cy + hy;
    }
    // A pixel's center is half a pixel in; a pixel's worth of slack either side.
    const auto clampInt = [](double v) { return int(std::clamp(v, -1e9, 1e9)); };
    const QRect box(QPoint(clampInt(std::floor(left)) - 1, clampInt(std::floor(top)) - 1),
                    QPoint(clampInt(std::ceil(right)) + 1, clampInt(std::ceil(bottom)) + 1));
    return box.intersected(whole);
}

void blend(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
           const Adjustments::Mask &mask) {
    bounds = bounds.intersected(image.rect()).intersected(layer.rect().translated(origin));
    if (bounds.isEmpty() || base.size() != image.size())
        return;
    const Weight weight(mask, image.size());
    // Detached here, once: scanLine detaches a shared image, which the bands mustn't race to do.
    image.detach();
    if (image.depth() == 64)
        blendPixels<Pixels16>(image, base, layer, origin, bounds, weight);
    else
        blendPixels<Pixels8>(image, base, layer, origin, bounds, weight);
}

QImage overlay(const Adjustments::Mask &mask, QSize size) {
    QImage image(size, QImage::Format_ARGB32);
    if (image.isNull())
        return image;
    const Weight weight(mask, size);
    inBands(size.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < size.width(); ++x)
                line[x] = qRgba(255, 0, 0, int(std::lround(std::clamp(weight(x + 0.5, y + 0.5), 0.0, 1.0) * 127.5)));
        }
    });
    return image;
}

QTransform orientTransform(QSizeF size, const Adjustments &edits) {
    const int w = qRound(size.width()), h = qRound(size.height());
    // The quarter turns as QImage::transformed applies them, then the geometry on the turned canvas.
    const QTransform turn = QImage::trueMatrix(QTransform().rotate(edits.rotation * 90), w, h);
    return turn * geometryTransform(QSizeF(rotatedSize(QSize(w, h), edits.rotation)), edits);
}

std::optional<QPointF> unorientPoint(QPointF shown, QSizeF size, const Adjustments &edits) {
    const QTransform forward = orientTransform(size, edits);
    bool invertible = false;
    const QTransform back = forward.inverted(&invertible);
    if (!invertible)
        return std::nullopt;
    const QPointF point = back.map(shown);
    // A point the plane shows has a positive denominator going forward; the inverse alone can't tell.
    const double denominator = forward.m13() * point.x() + forward.m23() * point.y() + forward.m33();
    if (!(denominator > 1e-9) || !std::isfinite(point.x()) || !std::isfinite(point.y()))
        return std::nullopt;
    return point;
}

Adjustments developKey(Adjustments edits) {
    edits.masks.clear();
    edits.rotation = 0;
    edits.clearGeometry();
    edits.crop = {};
    edits.cropAspect = {};
    for (int c = 0; c < Adjustments::Count; ++c)
        if (!rebuildsBase(Adjustments::Control(c)))
            edits.values[c] = 0;
    return edits;
}

std::optional<QImage> cachedLayer(const LayerKey &key) {
    QMutexLocker locker(&cacheLock);
    for (auto entry = cache.begin(); entry != cache.end(); ++entry)
        if (entry->key == key) {
            // The most recent last, so the oldest goes first.
            CachedLayer found = *entry;
            cache.erase(entry);
            cache.push_back(found);
            return found.layer;
        }
    return std::nullopt;
}

void storeLayer(const LayerKey &key, const QImage &layer) {
    if (qint64(key.size.width()) * key.size.height() > maxCachedPixels)
        return;
    QMutexLocker locker(&cacheLock);
    cache.push_back({key, layer});
    qint64 bytes = 0;
    for (const auto &entry : cache)
        bytes += entry.layer.sizeInBytes();
    while (bytes > cacheBytes && cache.size() > 1) {
        bytes -= cache.front().layer.sizeInBytes();
        cache.pop_front();
    }
}

int cachedLayerCount() {
    QMutexLocker locker(&cacheLock);
    return int(cache.size());
}

CacheLayers::CacheLayers() : m_previous(std::exchange(cachingLayers, true)) {}

CacheLayers::~CacheLayers() {
    cachingLayers = m_previous;
}

bool CacheLayers::active() {
    return cachingLayers;
}

void clearCache() {
    QMutexLocker locker(&cacheLock);
    cache.clear();
}

}  // namespace masks
