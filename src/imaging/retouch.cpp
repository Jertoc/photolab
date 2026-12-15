#include "retouch.h"

#include "bands.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <optional>

namespace retouch {
namespace {
using Spot = Adjustments::Spot;
using Color = std::array<double, 3>;

// The ring heal measures the surroundings on: just outside the circle, so a defect the circle covers
// isn't measured, at two radii and many angles, which averages out the photo's grain.
constexpr int ringAngles = 64;
constexpr std::array<double, 2> ringOffsets{0.5, 1.5};
// The membrane's harmonics: enough to follow a change of color across the spot, few enough to stay
// smooth.
constexpr int harmonics = 8;

// The pixel at (x, y), moved onto the image.
template <class P>
Color pixelAt(const QImage &image, int x, int y) {
    x = std::clamp(x, 0, image.width() - 1);
    y = std::clamp(y, 0, image.height() - 1);
    const auto p = reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y))[x];
    return {double(P::red(p)), double(P::green(p)), double(P::blue(p))};
}

// Bilinear, at a point in pixels (pixel centers at +0.5), edge pixels extended.
template <class P>
Color sample(const QImage &image, QPointF at) {
    const double fx = at.x() - 0.5, fy = at.y() - 0.5;
    const int x = int(std::floor(fx)), y = int(std::floor(fy));
    const double tx = fx - x, ty = fy - y;
    const Color a = pixelAt<P>(image, x, y), b = pixelAt<P>(image, x + 1, y), c = pixelAt<P>(image, x, y + 1),
                d = pixelAt<P>(image, x + 1, y + 1);
    Color out;
    for (int i = 0; i < 3; ++i)
        out[i] = (a[i] * (1 - tx) + b[i] * tx) * (1 - ty) + (c[i] * (1 - tx) + d[i] * tx) * ty;
    return out;
}

// The ring's points about a center, for a circle of radius.
std::vector<QPointF> ringPoints(double radius, int angles) {
    std::vector<QPointF> points;
    points.reserve(std::size_t(angles) * ringOffsets.size());
    for (int k = 0; k < angles; ++k) {
        const double t = 2 * M_PI * k / angles;
        for (const double offset : ringOffsets)
            points.emplace_back((radius + offset) * std::cos(t), (radius + offset) * std::sin(t));
    }
    return points;
}

// The membrane: the harmonic function on the disk of radius whose values on its edge are the first
// harmonics of the target's ring minus the source's. Coefficients of z^n, z the point over radius,
// per channel; the real part of their sum is the correction.
struct Membrane {
    double radius = 1;
    std::array<std::array<std::complex<double>, harmonics + 1>, 3> terms{};
    Color at(QPointF offset) const {
        const std::complex<double> z(offset.x() / radius, offset.y() / radius);
        Color out{terms[0][0].real(), terms[1][0].real(), terms[2][0].real()};
        std::complex<double> power = 1;
        for (int n = 1; n <= harmonics; ++n) {
            power *= z;
            for (int c = 0; c < 3; ++c)
                out[c] += (terms[c][n] * power).real();
        }
        return out;
    }
};

template <class P>
Membrane membrane(const QImage &image, const Placement &place) {
    Membrane result;
    result.radius = place.radius + (ringOffsets.front() + ringOffsets.back()) / 2;
    const QPointF shift = place.source - place.target;
    std::array<Color, ringAngles> differences{};
    for (int k = 0; k < ringAngles; ++k) {
        const double t = 2 * M_PI * k / ringAngles;
        const QPointF direction(std::cos(t), std::sin(t));
        for (const double offset : ringOffsets) {
            const QPointF at = place.target + direction * (place.radius + offset);
            const Color target = sample<P>(image, at), source = sample<P>(image, at + shift);
            for (int c = 0; c < 3; ++c)
                differences[k][c] += (target[c] - source[c]) / ringOffsets.size();
        }
    }
    for (int n = 0; n <= harmonics; ++n)
        for (int c = 0; c < 3; ++c) {
            std::complex<double> sum = 0;
            for (int k = 0; k < ringAngles; ++k)
                sum += differences[k][c] * std::polar(1.0, -2 * M_PI * n * k / ringAngles);
            // a_n - i b_n for n > 0, the mean for n = 0.
            result.terms[c][n] = sum * ((n == 0 ? 1.0 : 2.0) / ringAngles);
        }
    return result;
}

template <class P>
void applySpot(QImage &image, const Spot &spot) {
    const Placement place = placement(spot, image.size());
    if (place.bounds.isEmpty() || spot.opacity <= 0)
        return;
    // Whole pixels, so the source's texture isn't resampled.
    const QPoint shift((place.source - place.target).toPoint());
    const bool heal = spot.type == Spot::Heal;
    // Measured, and the source read, before any pixel changes: the source may overlap the target.
    Membrane correction;
    if (heal) {
        Placement whole = place;
        whole.source = place.target + QPointF(shift);
        correction = membrane<P>(image, whole);
    }
    const QRect bounds = place.bounds;
    std::vector<typename P::Pixel> source(std::size_t(bounds.width()) * bounds.height());
    inBands(bounds.height(), [&](int first, int last) {
        for (int row = first; row < last; ++row) {
            const int y = std::clamp(bounds.top() + row + shift.y(), 0, image.height() - 1);
            const auto *line = reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y));
            for (int column = 0; column < bounds.width(); ++column)
                source[std::size_t(row) * bounds.width() + column] =
                    line[std::clamp(bounds.left() + column + shift.x(), 0, image.width() - 1)];
        }
    });
    const double opacity = spot.opacity / double(Spot::MaxOpacity);
    inBands(bounds.height(), [&](int first, int last) {
        for (int row = first; row < last; ++row) {
            const int y = bounds.top() + row;
            auto *out = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
            for (int x = bounds.left(); x <= bounds.right(); ++x) {
                const QPointF offset(x + 0.5 - place.target.x(), y + 0.5 - place.target.y());
                const double w = weight(spot, place.radius, std::hypot(offset.x(), offset.y())) * opacity;
                if (w <= 0)
                    continue;
                const auto from = source[std::size_t(row) * bounds.width() + (x - bounds.left())];
                Color patch{double(P::red(from)), double(P::green(from)), double(P::blue(from))};
                if (heal) {
                    const Color add = correction.at(offset);
                    for (int c = 0; c < 3; ++c)
                        patch[c] += add[c];
                }
                const auto now = out[x];
                const auto mix = [w](int was, double with) {
                    return std::clamp(int(std::lround(was + (with - was) * w)), 0, P::max);
                };
                out[x] = P::make(mix(P::red(now), patch[0]), mix(P::green(now), patch[1]),
                                 mix(P::blue(now), patch[2]), P::alpha(now));
            }
        }
    });
}

double smoothstep(double from, double to, double v) {
    const double t = std::clamp((v - from) / (to - from), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

// Red eye and pet eye (slice 3), within the pupil: its radius pupil% of the circle's, full strength
// to 80% of it and fading to its edge.
template <class P>
void applyEye(QImage &image, const Spot &spot, QPointF lightDirection) {
    const Placement place = placement(spot, image.size());
    const double pupil = place.radius * spot.pupil / double(Spot::MaxPupil);
    if (place.bounds.isEmpty() || !(pupil > 0))
        return;
    const bool red = spot.type == Spot::RedEye;
    // Red eye: the pixel's own green and blue, kept from darken 0 down to a fifth at 100.
    const double keep = 1 - 0.8 * spot.darken / double(Spot::MaxDarken);
    // Pet eye's catchlight: up and to the left of the middle as shown, a fifth of the pupil wide.
    const QPointF light = place.target + lightDirection * pupil;
    const double lightRadius = std::max(1.0, 0.2 * pupil);
    inBands(place.bounds.height(), [&](int first, int last) {
        for (int row = first; row < last; ++row) {
            const int y = place.bounds.top() + row;
            auto *out = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
            for (int x = place.bounds.left(); x <= place.bounds.right(); ++x) {
                const double cx = x + 0.5, cy = y + 0.5;
                const double reach = 1 - smoothstep(0.8 * pupil, pupil, std::hypot(cx - place.target.x(), cy - place.target.y()));
                if (reach <= 0)
                    continue;
                const auto now = out[x];
                const double r = P::red(now), g = P::green(now), b = P::blue(now);
                double value, w;
                if (red) {
                    // Only where red stands above both green and blue: how far, against red, times
                    // how near green and blue are to each other (r - max over r - min): a red hue, not
                    // an orange or brown one. Green, blue, purple, hazel, and gray score 0; skin,
                    // eyelids, and brown irises about 0.15 to 0.25; a red pupil 0.45 and up.
                    const double above = r - std::max(g, b);
                    const double redness = above > 0 ? above / r * (above / (r - std::min(g, b))) : 0;
                    w = reach * smoothstep(0.3, 0.45, redness);
                    value = (g + b) / 2 * keep;
                } else {
                    // Eyeshine of any color: a dark neutral, a little of the pupil's brightness kept,
                    // never brighter than the pixel's own luminance, so a dark pupil isn't lifted.
                    w = reach;
                    const double luminance = 0.3 * r + 0.59 * g + 0.11 * b;
                    value = std::min(luminance, 0.05 * P::max + 0.1 * luminance);
                    if (spot.catchlight) {
                        const double lit = 1 - smoothstep(0.5 * lightRadius, lightRadius,
                                                          std::hypot(cx - light.x(), cy - light.y()));
                        value += (0.92 * P::max - value) * lit;
                    }
                }
                if (w <= 0)
                    continue;
                const auto mix = [w](double was, double with) {
                    return std::clamp(int(std::lround(was + (with - was) * w)), 0, P::max);
                };
                out[x] = P::make(mix(r, value), mix(g, value), mix(b, value), P::alpha(now));
            }
        }
    });
}

template <class P>
QPointF search(const QImage &image, QPointF target, double radius) {
    const QSizeF size = image.size();
    // Room for the circle and its ring inside the image.
    const double margin = radius + ringOffsets.back() + 1;
    const auto inside = [&](QPointF p) {
        return p.x() >= margin && p.x() <= size.width() - margin && p.y() >= margin &&
               p.y() <= size.height() - margin;
    };
    const double nearest = 2 * radius + ringOffsets.back() + 1;
    const double farthest = nearest + std::max(8 * radius, 24.0);
    // At most about 65 by 65 candidates.
    const double step = std::max(1.0, farthest / 32);
    const int angles = 32;
    const std::vector<QPointF> ring = ringPoints(radius, angles);
    std::vector<Color> wanted;
    wanted.reserve(ring.size());
    for (const QPointF p : ring)
        wanted.push_back(sample<P>(image, target + p));
    double best = std::numeric_limits<double>::infinity();
    std::optional<QPointF> found;
    const int reach = int(std::ceil(farthest / step));
    for (int j = -reach; j <= reach; ++j)
        for (int i = -reach; i <= reach; ++i) {
            const QPointF offset(i * step, j * step);
            const double distance = std::hypot(offset.x(), offset.y());
            const QPointF candidate = target + offset;
            if (distance < nearest || distance > farthest || !inside(candidate))
                continue;
            double score = 0;
            for (std::size_t r = 0; r < ring.size() && score < best; ++r) {
                const Color c = sample<P>(image, candidate + ring[r]);
                for (int k = 0; k < 3; ++k)
                    score += (c[k] - wanted[r][k]) * (c[k] - wanted[r][k]);
            }
            // Nearer is better among similar matches: a tenth more at the farthest.
            score *= 1 + 0.1 * (distance - nearest) / (farthest - nearest);
            if (score < best) {
                best = score;
                found = candidate;
            }
        }
    if (found)
        return *found;
    // No room: beside the target, toward the image's middle, moved inside as far as it goes.
    const double side = target.x() < size.width() / 2 ? nearest : -nearest;
    return {std::clamp(target.x() + side, 0.0, size.width()), std::clamp(target.y(), 0.0, size.height())};
}
}  // namespace

Placement placement(const Spot &spot, QSize size) {
    Placement place;
    if (size.isEmpty())
        return place;
    const double width = size.width(), height = size.height();
    place.radius = spot.size * 0.5 * std::hypot(width, height);
    place.target = QPointF(spot.target.x() * width, spot.target.y() * height);
    // The source's circle inside the photo where it fits; its middle where it doesn't.
    const auto within = [&](double v, double extent) {
        return place.radius * 2 >= extent ? extent / 2 : std::clamp(v, place.radius, extent - place.radius);
    };
    place.source = QPointF(within(spot.source.x() * width, width), within(spot.source.y() * height, height));
    const QRect circle(QPoint(int(std::floor(place.target.x() - place.radius)),
                              int(std::floor(place.target.y() - place.radius))),
                       QPoint(int(std::ceil(place.target.x() + place.radius)),
                              int(std::ceil(place.target.y() + place.radius))));
    place.bounds = circle.intersected(QRect(QPoint(0, 0), size));
    return place;
}

double weight(const Spot &spot, double radius, double distance) {
    if (!(distance < radius))
        return 0;
    const double inner = radius * (1 - spot.feather / double(Spot::MaxFeather));
    if (distance <= inner)
        return 1;
    const double t = (radius - distance) / (radius - inner);
    return t * t * (3 - 2 * t);
}

QTransform shownTurn(const Adjustments &edits) {
    // As orientPhoto maps the unturned photo: turned, flipped, then straightened.
    return QTransform().rotate(edits.rotation * 90) *
           QTransform::fromScale(edits.flipHorizontal ? -1 : 1, edits.flipVertical ? -1 : 1) *
           QTransform().rotate(edits.straighten / 10.0);
}

void apply(QImage &image, const Adjustments &edits) {
    apply(image, edits.spots, shownTurn(edits));
}

void apply(QImage &image, const std::vector<Spot> &spots, const QTransform &shown) {
    if (spots.empty() || image.isNull())
        return;
    // Detached here, once: scanLine detaches a shared image, which the bands mustn't race to do.
    image.detach();
    const bool deep = image.depth() == 64;
    // The catchlight's place in the unturned photo for up and to the left as shown.
    const QPointF light = shown.isInvertible() ? shown.inverted().map(QPointF(-0.35, -0.35)) : QPointF(-0.35, -0.35);
    for (const auto &spot : spots) {
        if (spot.isEye()) {
            if (deep)
                applyEye<Pixels16>(image, spot, light);
            else
                applyEye<Pixels8>(image, spot, light);
        } else if (deep) {
            applySpot<Pixels16>(image, spot);
        } else {
            applySpot<Pixels8>(image, spot);
        }
    }
}

QPointF findSource(const QImage &image, QPointF target, double radius) {
    if (image.isNull())
        return target;
    if (image.format() == QImage::Format_RGBA64 || image.format() == QImage::Format_RGBX64)
        return search<Pixels16>(image, target, radius);
    if (image.format() == QImage::Format_ARGB32 || image.format() == QImage::Format_RGB32)
        return search<Pixels8>(image, target, radius);
    return search<Pixels8>(image.convertToFormat(QImage::Format_ARGB32), target, radius);
}

}  // namespace retouch
