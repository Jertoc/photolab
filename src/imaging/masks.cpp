#include "masks.h"

#include "bands.h"
#include "develop.h"
#include "pixels.h"

#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <memory>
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

thread_local bool cachingLayers = false;

using Stroke = Adjustments::Mask::Stroke;

// A straight piece of a stroke's path, in the image's pixels, none longer than the brush's radius
// (so its box, widened by the radius, holds little more than the brush covers).
struct Piece {
    double ax, ay, bx, by;
    double left(double r) const { return std::min(ax, bx) - r; }
    double right(double r) const { return std::max(ax, bx) + r; }
    double top(double r) const { return std::min(ay, by) - r; }
    double bottom(double r) const { return std::max(ay, by) + r; }
    // The squared distance from (x, y) to the piece.
    double distance2(double x, double y) const {
        const double dx = bx - ax, dy = by - ay, length2 = dx * dx + dy * dy;
        double t = length2 > 0 ? ((x - ax) * dx + (y - ay) * dy) / length2 : 0;
        t = std::clamp(t, 0.0, 1.0);
        const double px = ax + t * dx - x, py = ay + t * dy - y;
        return px * px + py * py;
    }
};

// A stroke as the brush covers it in an image of a size: its pieces, radius, and where the feather
// starts, in pixels.
struct StrokeShape {
    std::vector<Piece> pieces;
    double radius = 0, inner = 0;
    float flow = 1;
    bool erase = false;

    StrokeShape(const Stroke &stroke, QSize size) {
        const double w = size.width(), h = size.height();
        radius = std::max(1e-9, stroke.size * 0.5 * std::hypot(w, h));
        inner = radius * (1 - stroke.feather / double(Adjustments::Mask::MaxFeather));
        flow = float(stroke.flow) / float(Adjustments::Mask::MaxFlow);
        erase = stroke.erase;
        const auto pixel = [&](QPointF p) { return QPointF(p.x() * w, p.y() * h); };
        if (stroke.points.size() == 1) {
            const QPointF a = pixel(stroke.points.front());
            pieces.push_back({a.x(), a.y(), a.x(), a.y()});
            return;
        }
        for (std::size_t i = 1; i < stroke.points.size(); ++i) {
            const QPointF a = pixel(stroke.points[i - 1]), b = pixel(stroke.points[i]);
            const int n = std::clamp(int(std::ceil(std::hypot(b.x() - a.x(), b.y() - a.y()) / radius)), 1, 1 << 16);
            for (int k = 0; k < n; ++k) {
                const QPointF from = a + (b - a) * (double(k) / n), to = a + (b - a) * (double(k + 1) / n);
                pieces.push_back({from.x(), from.y(), to.x(), to.y()});
            }
        }
    }
    // How much the brush covers a pixel center at squared distance d2 from the path: 1 within inner,
    // fading smoothly to 0 at the radius.
    float coverage(double d2) const {
        if (!(d2 < radius * radius))
            return 0;
        const double d = std::sqrt(d2);
        if (d <= inner)
            return 1;
        return float(1 - smooth((d - inner) / (radius - inner)));
    }
    // The stroke's effect on a weight it covers by coverage.
    float apply(float weight, float coverage) const {
        return erase ? weight * (1 - flow * coverage) : weight + (1 - weight) * flow * coverage;
    }
    QRectF bounds() const {
        if (pieces.empty())
            return {};
        double l = pieces[0].left(radius), r = pieces[0].right(radius), t = pieces[0].top(radius),
               b = pieces[0].bottom(radius);
        for (const Piece &p : pieces) {
            l = std::min(l, p.left(radius));
            r = std::max(r, p.right(radius));
            t = std::min(t, p.top(radius));
            b = std::max(b, p.bottom(radius));
        }
        return QRectF(QPointF(l, t), QPointF(r, b));
    }
};

// The pixels whose centers a box (in pixels) may reach, with a pixel of slack.
QRect pixelsOf(QRectF box, QSize size) {
    const auto clampInt = [](double v) { return int(std::clamp(v, -1e9, 1e9)); };
    const QRect pixels(QPoint(clampInt(std::floor(box.left())) - 1, clampInt(std::floor(box.top())) - 1),
                       QPoint(clampInt(std::ceil(box.right())) + 1, clampInt(std::ceil(box.bottom())) + 1));
    return pixels.intersected(QRect(QPoint(0, 0), size));
}

// A brush mask's weight before Invert, over rect of an image; 0 outside it.
struct BrushMap {
    QRect rect;
    std::vector<float> weight;
    float at(int x, int y) const {
        return rect.contains(x, y) ? weight[std::size_t(y - rect.top()) * rect.width() + (x - rect.left())] : 0.0f;
    }
};

// Paints or erases one stroke on a map, row by row. A pixel takes the coverage of its nearest point
// of the path, so a stroke never builds up on itself; strokes build up on each other.
void applyStroke(BrushMap &map, const Stroke &stroke, QSize size) {
    const StrokeShape shape(stroke, size);
    const QRect box = pixelsOf(shape.bounds(), size).intersected(map.rect);
    if (box.isEmpty())
        return;
    // The pieces each 16 rows reach.
    constexpr int tileRows = 16;
    std::vector<std::vector<int>> tiles((box.height() + tileRows - 1) / tileRows);
    const double r = shape.radius;
    for (int i = 0; i < int(shape.pieces.size()); ++i) {
        const Piece &p = shape.pieces[i];
        const int first = std::max(box.top(), int(std::ceil(p.top(r) - 0.5))) - box.top();
        const int last = std::min(box.bottom(), int(std::floor(p.bottom(r) - 0.5))) - box.top();
        for (int tile = std::max(0, first) / tileRows; first <= last && tile <= last / tileRows; ++tile)
            tiles[tile].push_back(i);
    }
    inBands(box.height(), [&](int first, int last) {
        std::vector<double> nearest(box.width(), std::numeric_limits<double>::infinity());
        for (int row = first; row < last; ++row) {
            const int y = box.top() + row;
            const double cy = y + 0.5;
            int low = box.width(), high = -1;
            for (const int i : tiles[row / tileRows]) {
                const Piece &p = shape.pieces[i];
                if (cy < p.top(r) || cy > p.bottom(r))
                    continue;
                const int from = std::max(0, int(std::ceil(p.left(r) - 0.5)) - box.left());
                const int to = std::min(box.width() - 1, int(std::floor(p.right(r) - 0.5)) - box.left());
                for (int x = from; x <= to; ++x)
                    nearest[x] = std::min(nearest[x], p.distance2(box.left() + x + 0.5, cy));
                low = std::min(low, from);
                high = std::max(high, to);
            }
            float *line = map.weight.data() + std::size_t(y - map.rect.top()) * map.rect.width() - map.rect.left();
            for (int x = low; x <= high; ++x) {
                const float c = shape.coverage(nearest[x]);
                nearest[x] = std::numeric_limits<double>::infinity();
                if (c > 0) {
                    float &w = line[box.left() + x];
                    w = shape.apply(w, c);
                }
            }
        }
    });
}

// Whether a brush mask's strokes are within the rendering work a mask may take, so a hand-made
// recipe that skipped the catalog's and the editor's checks still paints nothing rather than
// taking seconds and gigabytes (review of #213).
bool renderable(const Adjustments::Mask &mask) {
    const auto [pieces, coverage] = mask.brushWork();
    return pieces <= Adjustments::Mask::MaxBrushPieces && coverage <= Adjustments::Mask::MaxBrushCoverage;
}

// The same weight at one pixel center, worked out alone.
float brushWeightAt(const Adjustments::Mask &mask, QSize size, double x, double y) {
    float weight = 0;
    if (!renderable(mask))
        return weight;
    for (const Stroke &stroke : mask.strokes) {
        const StrokeShape shape(stroke, size);
        double nearest = std::numeric_limits<double>::infinity();
        for (const Piece &p : shape.pieces)
            nearest = std::min(nearest, p.distance2(x, y));
        const float c = shape.coverage(nearest);
        if (c > 0)
            weight = shape.apply(weight, c);
    }
    return weight;
}

QRect brushReach(const Adjustments::Mask &mask, QSize size) {
    QRect reach;
    if (!renderable(mask))
        return reach;
    for (const Stroke &stroke : mask.strokes)
        if (!stroke.erase)
            reach = reach.united(pixelsOf(StrokeShape(stroke, size).bounds(), size));
    return reach;
}

// The preview's brush maps, by size and strokes, so a mask's other settings, and the stroke being
// painted, don't paint its earlier strokes again.
struct CachedMap {
    QSize size;
    std::vector<Stroke> strokes;
    std::shared_ptr<const BrushMap> map;
};
QMutex mapLock;
// Least recently used first.
std::deque<CachedMap> mapCache;
constexpr qint64 mapCacheBytes = 48ll * 1024 * 1024;
// Maps painted from no cached map, for the tests.
int fullPaints = 0;

// Whether a stroke is another as it grew: the same brush, and its points and more.
bool grewFrom(const Stroke &stroke, const Stroke &before) {
    return stroke.size == before.size && stroke.feather == before.feather && stroke.flow == before.flow &&
           stroke.erase == before.erase && stroke.points.size() >= before.points.size() &&
           std::equal(before.points.begin(), before.points.end(), stroke.points.begin());
}

// Keeps a map, in place of the same strokes as they were before the last one grew: while a stroke is
// painted, it is not needed again (review of #213: each update added a map, so the one of the
// strokes before, which every update starts from, soon fell out).
void storeMap(QSize size, std::vector<Stroke> strokes, std::shared_ptr<const BrushMap> map) {
    QMutexLocker locker(&mapLock);
    mapCache.erase(std::remove_if(mapCache.begin(), mapCache.end(),
                                  [&](const CachedMap &entry) {
                                      return entry.size == size && entry.strokes.size() == strokes.size() &&
                                             !strokes.empty() &&
                                             std::equal(strokes.begin(), strokes.end() - 1, entry.strokes.begin()) &&
                                             grewFrom(strokes.back(), entry.strokes.back());
                                  }),
                   mapCache.end());
    mapCache.push_back({size, std::move(strokes), std::move(map)});
    qint64 bytes = 0;
    for (const auto &entry : mapCache)
        bytes += qint64(entry.map->weight.size() * sizeof(float));
    while (bytes > mapCacheBytes && mapCache.size() > 1) {
        bytes -= qint64(mapCache.front().map->weight.size() * sizeof(float));
        mapCache.pop_front();
    }
}

// The mask's map for an image of size: the editor's preview keeps whole-image maps, and reuses the
// longest run of first strokes it has; anything else paints the strokes' reach.
std::shared_ptr<const BrushMap> brushMap(const Adjustments::Mask &mask, QSize size) {
    auto map = std::make_shared<BrushMap>();
    if (!renderable(mask))
        return map;
    const bool cached = cachingLayers && qint64(size.width()) * size.height() <= maxCachedPixels;
    std::size_t done = 0;
    if (cached) {
        QMutexLocker locker(&mapLock);
        auto best = mapCache.end();
        for (auto entry = mapCache.begin(); entry != mapCache.end(); ++entry) {
            if (entry->size != size || entry->strokes.size() > mask.strokes.size() ||
                (best != mapCache.end() && entry->strokes.size() <= best->strokes.size()))
                continue;
            if (std::equal(entry->strokes.begin(), entry->strokes.end(), mask.strokes.begin()))
                best = entry;
        }
        if (best != mapCache.end()) {
            // Used last, so kept longest.
            CachedMap used = std::move(*best);
            mapCache.erase(best);
            mapCache.push_back(std::move(used));
            if (mapCache.back().strokes.size() == mask.strokes.size())
                return mapCache.back().map;
            *map = *mapCache.back().map;
            done = mapCache.back().strokes.size();
        }
    }
    if (!done) {
        if (cached && !mask.strokes.empty()) {
            QMutexLocker locker(&mapLock);
            ++fullPaints;
        }
        map->rect = cached ? QRect(QPoint(0, 0), size) : brushReach(mask, size);
        map->weight.assign(std::size_t(std::max(0, map->rect.width())) * std::max(0, map->rect.height()), 0.0f);
    }
    for (std::size_t i = done; i < mask.strokes.size(); ++i) {
        applyStroke(*map, mask.strokes[i], size);
        // Before the last stroke too: while it is painted, it changes and the rest doesn't.
        if (cached && mask.strokes.size() >= 2 && i + 2 == mask.strokes.size() && i + 1 > done)
            storeMap(size, std::vector<Stroke>(mask.strokes.begin(), mask.strokes.begin() + i + 1),
                     std::make_shared<BrushMap>(*map));
    }
    if (cached)
        storeMap(size, mask.strokes, map);
    return map;
}

// A mask's weight for an image of one size, with everything per pixel worked out once.
struct Weight {
    bool linear, invert;
    // Brush: its painted weight.
    std::shared_ptr<const BrushMap> brush;
    // Linear: t = (x - sx) * dx + (y - sy) * dy, scaled so it runs from 0 at start to 1 at end.
    double sx = 0, sy = 0, dx = 0, dy = 0;
    // Radial: the center, the axes' directions over their radii, and where the fade starts.
    double cx = 0, cy = 0, ux = 0, uy = 0, vx = 0, vy = 0, inner = 1;

    Weight(const Adjustments::Mask &mask, QSize size) : linear(mask.kind == Adjustments::Mask::Linear), invert(mask.invert) {
        if (mask.kind == Adjustments::Mask::Brush) {
            brush = brushMap(mask, size);
            return;
        }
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
        if (brush) {
            weight = brush->at(int(std::floor(x)), int(std::floor(y)));
        } else if (linear) {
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
QMutex cacheLock;
std::deque<CachedLayer> cache;
constexpr qint64 cacheBytes = 64ll * 1024 * 1024;
}  // namespace

double weightAt(const Adjustments::Mask &mask, QSize size, QPointF pixel) {
    if (mask.kind == Adjustments::Mask::Brush) {
        // A pixel center's, as the map holds it.
        const double weight =
            brushWeightAt(mask, size, std::floor(pixel.x()) + 0.5, std::floor(pixel.y()) + 0.5);
        return mask.invert ? 1 - weight : weight;
    }
    return Weight(mask, size)(pixel.x(), pixel.y());
}

QRect reach(const Adjustments::Mask &mask, QSize size) {
    const QRect whole(QPoint(0, 0), size);
    if (size.isEmpty())
        return {};
    const double w = size.width(), h = size.height();
    double left, top, right, bottom;
    if (mask.kind == Adjustments::Mask::Brush)
        return mask.invert ? whole : brushReach(mask, size);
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
    {
        QMutexLocker locker(&cacheLock);
        cache.clear();
    }
    QMutexLocker locker(&mapLock);
    mapCache.clear();
    fullPaints = 0;
}

int fullBrushPaints() {
    QMutexLocker locker(&mapLock);
    return fullPaints;
}

int cachedBrushMapCount() {
    QMutexLocker locker(&mapLock);
    return int(mapCache.size());
}

}  // namespace masks
