#include "masks.h"

#include "bands.h"
#include "develop.h"
#include "pixels.h"

#include <QMutex>
#include <QMutexLocker>
#include <QRgba64>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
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
using Component = Adjustments::MaskComponent;

// A mask's parts together (slice 4), so each part's strokes are refused with the rest of the mask's.
template <typename M>
bool renderable(const M &mask) {
    const auto [pieces, coverage] = mask.brushWork();
    return pieces <= Adjustments::Mask::MaxBrushPieces && coverage <= Adjustments::Mask::MaxBrushCoverage;
}

// The same weight at one pixel center, worked out alone.
float brushWeightAt(const Component &mask, QSize size, double x, double y) {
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

QRect brushReach(const Component &mask, QSize size) {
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
std::shared_ptr<const BrushMap> brushMap(const Component &mask, QSize size) {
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

// Range masks (slice 3): CIE Lab (D65) of a pixel of the photo as developed, taken as sRGB. Tables
// decode each 8-bit and 16-bit level to linear light, and give Lab's f(t) on a 1/65535 grid of t,
// where the error is below 0.01 of L*.
struct LabTables {
    std::array<float, 256> linear8{};
    std::vector<float> linear16 = std::vector<float>(65536);
    std::vector<float> f = std::vector<float>(65537);
    LabTables() {
        const auto decode = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        for (int i = 0; i < 256; ++i)
            linear8[i] = float(decode(i / 255.0));
        for (int i = 0; i < 65536; ++i)
            linear16[i] = float(decode(i / 65535.0));
        for (int i = 0; i <= 65536; ++i)
            f[i] = float(labF(i / 65536.0));
    }
    static double labF(double t) {
        constexpr double d = 6.0 / 29;
        return t > d * d * d ? std::cbrt(t) : t / (3 * d * d) + 4.0 / 29;
    }
    float fOf(double t) const { return f[std::size_t(std::lround(std::clamp(t, 0.0, 1.0) * 65536))]; }
    static const LabTables &get() {
        static const LabTables tables;
        return tables;
    }
};

// Lab of linear sRGB (D65 white, Y of white 1).
Adjustments::Mask::LabColor labOfLinear(double r, double g, double b, bool exact) {
    const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047;
    const double y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    const double z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883;
    const auto f = [exact](double t) {
        return exact ? LabTables::labF(std::max(0.0, t)) : double(LabTables::get().fOf(t));
    };
    const double fx = f(x), fy = f(y), fz = f(z);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

// A range mask's weight of a pixel by its color (before Invert).
struct RangeWeight {
    bool color = false;
    double low = 0, high = 100, lowSmoothness = 0, highSmoothness = 0;
    std::vector<Adjustments::Mask::LabColor> samples;
    // Full weight within inner of a sample, none beyond outer, in Lab with L* counted at half.
    double inner = 0, outer = 0;

    explicit RangeWeight(const Component &mask) : color(mask.kind == Adjustments::Mask::Color) {
        low = mask.low;
        high = mask.high;
        lowSmoothness = mask.lowSmoothness;
        highSmoothness = mask.highSmoothness;
        samples = mask.samples;
        outer = 2 + mask.amount / 2.0;
        inner = outer / 2;
    }
    double operator()(const Adjustments::Mask::LabColor &lab) const {
        if (!color) {
            if (lab.l < low)
                return lowSmoothness > 0 ? 1 - smooth((low - lab.l) / lowSmoothness) : 0;
            if (lab.l > high)
                return highSmoothness > 0 ? 1 - smooth((lab.l - high) / highSmoothness) : 0;
            return 1;
        }
        double nearest = std::numeric_limits<double>::infinity();
        for (const auto &s : samples) {
            const double dl = (lab.l - s.l) / 2, da = lab.a - s.a, db = lab.b - s.b;
            nearest = std::min(nearest, dl * dl + da * da + db * db);
        }
        if (!(nearest < outer * outer))
            return 0;
        return 1 - smooth((std::sqrt(nearest) - inner) / (outer - inner));
    }
    // The weight of base's pixel (x, y), clamped into it.
    double at(const QImage &base, int x, int y) const {
        x = std::clamp(x, 0, base.width() - 1);
        y = std::clamp(y, 0, base.height() - 1);
        const LabTables &tables = LabTables::get();
        double r, g, b;
        if (base.depth() == 64) {
            const QRgba64 p = reinterpret_cast<const QRgba64 *>(base.constScanLine(y))[x];
            r = tables.linear16[p.red()];
            g = tables.linear16[p.green()];
            b = tables.linear16[p.blue()];
        } else {
            const QRgb p = reinterpret_cast<const QRgb *>(base.constScanLine(y))[x];
            r = tables.linear8[qRed(p)];
            g = tables.linear8[qGreen(p)];
            b = tables.linear8[qBlue(p)];
        }
        return (*this)(labOfLinear(r, g, b, false));
    }
};

bool isRange(const Component &mask) {
    return mask.kind == Adjustments::Mask::Luminance || mask.kind == Adjustments::Mask::Color;
}

// A component's weight for an image of one size, inverted if invert, with everything per pixel
// worked out once. A range component weighs base's pixels, the photo developed without masks at that
// size; with no such image it weighs nothing.
struct Weight {
    bool linear, invert;
    // Range: the weight of the pixel's color in base.
    std::optional<RangeWeight> range;
    const QImage *base = nullptr;
    // Brush: its painted weight.
    std::shared_ptr<const BrushMap> brush;
    // Auto (issue #23): its coverage map, and the scale from the image's pixels to the map's.
    bool automatic = false;
    QImage coverage;
    double mx = 0, my = 0;
    // Linear: t = (x - sx) * dx + (y - sy) * dy, scaled so it runs from 0 at start to 1 at end.
    double sx = 0, sy = 0, dx = 0, dy = 0;
    // Radial: the center, the axes' directions over their radii, and where the fade starts.
    double cx = 0, cy = 0, ux = 0, uy = 0, vx = 0, vy = 0, inner = 1;

    Weight(const Component &mask, bool inverted, QSize size, const QImage *developed = nullptr)
        : linear(mask.kind == Adjustments::Mask::Linear), invert(inverted) {
        if (isRange(mask)) {
            range.emplace(mask);
            if (developed && developed->size() == size && !developed->isNull())
                base = developed;
            return;
        }
        if (mask.kind == Adjustments::Mask::Brush) {
            brush = brushMap(mask, size);
            return;
        }
        const double w = size.width(), h = size.height();
        if (mask.kind == Adjustments::Mask::Auto) {
            automatic = true;
            coverage = mask.coverage;
            if (coverage.format() != QImage::Format_Grayscale8 || coverage.isNull() || size.isEmpty())
                coverage = QImage();
            mx = coverage.width() / w;
            my = coverage.height() / h;
            return;
        }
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

    // The map's weight at a point of the image, bilinear between the map's pixel centers and held at
    // its edges, so a map of any size covers the photo exactly; none without a map.
    double coverageAt(double x, double y) const {
        if (coverage.isNull())
            return 0;
        const int cw = coverage.width(), ch = coverage.height();
        const double u = std::clamp(x * mx - 0.5, 0.0, cw - 1.0), v = std::clamp(y * my - 0.5, 0.0, ch - 1.0);
        const int x0 = int(u), y0 = int(v), x1 = std::min(x0 + 1, cw - 1), y1 = std::min(y0 + 1, ch - 1);
        const double fx = u - x0, fy = v - y0;
        const uchar *top = coverage.constScanLine(y0), *bottom = coverage.constScanLine(y1);
        const double upper = top[x0] + (top[x1] - top[x0]) * fx;
        const double lower = bottom[x0] + (bottom[x1] - bottom[x0]) * fx;
        return (upper + (lower - upper) * fy) / 255;
    }

    double operator()(double x, double y) const {
        double weight;
        if (range) {
            weight = base ? range->at(*base, int(std::floor(x)), int(std::floor(y))) : 0;
        } else if (brush) {
            weight = brush->at(int(std::floor(x)), int(std::floor(y)));
        } else if (automatic) {
            weight = coverageAt(x, y);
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

// Soft combining (slice 4, maintainer decision): add a + b - ab, subtract a(1 - b), intersect ab,
// all within 0 to 1 and as smooth as their parts.
double combine(Adjustments::Mask::Mode mode, double a, double b) {
    switch (mode) {
    case Adjustments::Mask::Add:
        return a + b - a * b;
    case Adjustments::Mask::Subtract:
        return a * (1 - b);
    case Adjustments::Mask::Intersect:
        return a * b;
    }
    return a;
}

// A mask's weight: its parts' weights, each inverted on its own, combined in order, then inverted if
// the mask is.
struct MaskWeight {
    std::vector<Weight> parts;
    std::vector<Adjustments::Mask::Mode> modes;
    bool invert = false;

    MaskWeight(const Adjustments::Mask &mask, QSize size, const QImage *developed) : invert(mask.invert) {
        const bool paints = renderable(mask);
        for (int p = 0; p < mask.partCount(); ++p) {
            Component unpainted;
            if (!paints && mask.component(p).kind == Adjustments::Mask::Brush)
                unpainted.kind = Adjustments::Mask::Brush;
            parts.emplace_back(unpainted.kind == Adjustments::Mask::Brush ? unpainted : mask.component(p),
                               mask.partInverted(p), size, developed);
            modes.push_back(mask.partMode(p));
        }
    }
    double operator()(double x, double y) const {
        double weight = parts[0](x, y);
        for (std::size_t p = 1; p < parts.size(); ++p) {
            // Nothing left to subtract from or intersect with.
            if (weight <= 0 && modes[p] != Adjustments::Mask::Add)
                continue;
            weight = combine(modes[p], weight, parts[p](x, y));
        }
        return invert ? 1 - weight : weight;
    }
};

template <typename P>
void blendPixels(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
                 const MaskWeight &weight) {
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

namespace {
double componentWeightAt(const Component &component, bool invert, QSize size, QPointF pixel, const QImage &base) {
    if (component.kind == Adjustments::Mask::Brush) {
        // A pixel center's, as the map holds it.
        const double weight =
            brushWeightAt(component, size, std::floor(pixel.x()) + 0.5, std::floor(pixel.y()) + 0.5);
        return invert ? 1 - weight : weight;
    }
    return Weight(component, invert, size, &base)(pixel.x(), pixel.y());
}

// A component's reach, inverted if invert: the pixels whose weight can be above 0, possibly more.
QRect componentReach(const Component &mask, bool invert, QSize size);
}  // namespace

double weightAt(const Adjustments::Mask &mask, QSize size, QPointF pixel, const QImage &base) {
    const bool paints = renderable(mask);
    const auto partWeight = [&](int p) {
        Component unpainted;
        unpainted.kind = Adjustments::Mask::Brush;
        const Component &component =
            !paints && mask.component(p).kind == Adjustments::Mask::Brush ? unpainted : mask.component(p);
        return componentWeightAt(component, mask.partInverted(p), size, pixel, base);
    };
    double weight = partWeight(0);
    for (int p = 1; p < mask.partCount(); ++p)
        weight = combine(mask.partMode(p), weight, partWeight(p));
    return mask.invert ? 1 - weight : weight;
}

Adjustments::Mask::LabColor labOf(double red, double green, double blue) {
    const auto decode = [](double v) {
        v = std::clamp(v, 0.0, 1.0);
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return labOfLinear(decode(red), decode(green), decode(blue), true);
}

QColor colorOf(const Adjustments::Mask::LabColor &lab) {
    const double fy = (lab.l + 16) / 116, fx = fy + lab.a / 500, fz = fy - lab.b / 200;
    constexpr double d = 6.0 / 29;
    const auto inverse = [&](double f) { return f > d ? f * f * f : 3 * d * d * (f - 4.0 / 29); };
    const double x = 0.95047 * inverse(fx), y = inverse(fy), z = 1.08883 * inverse(fz);
    const double r = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    const double g = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    const double b = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z;
    const auto encode = [](double v) {
        v = std::clamp(v, 0.0, 1.0);
        return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    };
    return QColor::fromRgbF(float(encode(r)), float(encode(g)), float(encode(b)));
}

std::optional<Adjustments::Mask::LabColor> sampleColor(const QImage &base, QPointF pixel, int radius) {
    if (base.isNull() || !(pixel.x() >= 0 && pixel.x() < base.width() && pixel.y() >= 0 && pixel.y() < base.height()))
        return std::nullopt;
    const LabTables &tables = LabTables::get();
    const int cx = int(std::floor(pixel.x())), cy = int(std::floor(pixel.y()));
    double r = 0, g = 0, b = 0;
    int n = 0;
    for (int y = std::max(0, cy - radius); y <= std::min(base.height() - 1, cy + radius); ++y)
        for (int x = std::max(0, cx - radius); x <= std::min(base.width() - 1, cx + radius); ++x) {
            if (base.depth() == 64) {
                const QRgba64 p = reinterpret_cast<const QRgba64 *>(base.constScanLine(y))[x];
                r += tables.linear16[p.red()];
                g += tables.linear16[p.green()];
                b += tables.linear16[p.blue()];
            } else {
                const QRgb p = base.pixel(x, y);
                r += tables.linear8[qRed(p)];
                g += tables.linear8[qGreen(p)];
                b += tables.linear8[qBlue(p)];
            }
            ++n;
        }
    // Averaged in linear light, as the eye mixes a small patch.
    return labOfLinear(r / n, g / n, b / n, true);
}

QRect reach(const Adjustments::Mask &mask, QSize size) {
    if (size.isEmpty())
        return {};
    // One part: the mask's invert is the part's.
    if (mask.partCount() == 1)
        return componentReach(mask, mask.partInvert != mask.invert, size);
    // Inverted after combining, anywhere.
    if (mask.invert)
        return QRect(QPoint(0, 0), size);
    // Add takes in its part's reach; subtract only lowers the weight; intersect keeps only where both
    // reach.
    QRect bounds = componentReach(mask, mask.partInvert, size);
    for (int p = 1; p < mask.partCount(); ++p) {
        const QRect part = componentReach(mask.component(p), mask.partInverted(p), size);
        if (mask.partMode(p) == Adjustments::Mask::Add)
            bounds = bounds.united(part);
        else if (mask.partMode(p) == Adjustments::Mask::Intersect)
            bounds = bounds.intersected(part);
    }
    return bounds;
}

namespace {
QRect componentReach(const Component &mask, bool invert, QSize size) {
    const QRect whole(QPoint(0, 0), size);
    if (size.isEmpty())
        return {};
    const double w = size.width(), h = size.height();
    double left, top, right, bottom;
    if (mask.kind == Adjustments::Mask::Brush)
        return invert ? whole : brushReach(mask, size);
    // A range mask can weigh any pixel, by its color; an automatic one, by its map, is held to its map's
    // pixels above 0 (with a map pixel's worth of slack for the bilinear blend), or anywhere inverted.
    if (isRange(mask))
        return whole;
    if (mask.kind == Adjustments::Mask::Auto) {
        const QImage &map = mask.coverage;
        if (invert || map.isNull() || map.format() != QImage::Format_Grayscale8)
            return invert ? whole : QRect();
        int left = map.width(), top = map.height(), right = -1, bottom = -1;
        for (int y = 0; y < map.height(); ++y) {
            const uchar *line = map.constScanLine(y);
            for (int x = 0; x < map.width(); ++x)
                if (line[x]) {
                    left = std::min(left, x);
                    right = std::max(right, x);
                    top = std::min(top, y);
                    bottom = std::max(bottom, y);
                }
        }
        if (right < 0)
            return {};
        const double sx = w / map.width(), sy = h / map.height();
        return QRect(QPoint(int(std::floor((left - 1) * sx)) - 1, int(std::floor((top - 1) * sy)) - 1),
                     QPoint(int(std::ceil((right + 2) * sx)) + 1, int(std::ceil((bottom + 2) * sy)) + 1))
            .intersected(whole);
    }
    if (mask.kind == Adjustments::Mask::Linear) {
        // The photo's outline cut by the half-plane where the weight can be above 0: before end, or,
        // inverted, past start. g(p) > 0 there.
        const double sx = mask.start.x() * w, sy = mask.start.y() * h;
        const double ex = mask.end.x() * w - sx, ey = mask.end.y() * h - sy;
        const double length = ex * ex + ey * ey;
        const auto g = [&](QPointF p) {
            const double along = (p.x() - sx) * ex + (p.y() - sy) * ey;
            return invert ? along : length - along;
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
        if (invert)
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
}  // namespace

void blend(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
           const Adjustments::Mask &mask) {
    bounds = bounds.intersected(image.rect()).intersected(layer.rect().translated(origin));
    if (bounds.isEmpty() || base.size() != image.size())
        return;
    const MaskWeight weight(mask, image.size(), &base);
    // Detached here, once: scanLine detaches a shared image, which the bands mustn't race to do.
    image.detach();
    if (image.depth() == 64)
        blendPixels<Pixels16>(image, base, layer, origin, bounds, weight);
    else
        blendPixels<Pixels8>(image, base, layer, origin, bounds, weight);
}

QImage overlay(const Adjustments::Mask &mask, QSize size, const QImage &base) {
    QImage image(size, QImage::Format_ARGB32);
    if (image.isNull())
        return image;
    const MaskWeight weight(mask, size, &base);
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
    // Applied after the masks' layers are blended (issue #25), so not part of a layer.
    edits.lensBlur = {};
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

std::function<float(int, int)> brushWeights(const Adjustments::MaskComponent &brush, QSize size) {
    std::shared_ptr<const BrushMap> map = brushMap(brush, size);
    return [map](int x, int y) { return map->at(x, y); };
}

int cachedBrushMapCount() {
    QMutexLocker locker(&mapLock);
    return int(mapCache.size());
}

}  // namespace masks
