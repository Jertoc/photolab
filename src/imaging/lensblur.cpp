#include "lensblur.h"

#include "bands.h"
#include "masks.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace lensblur {

double strength(const Adjustments::LensBlur &blur, double depth) {
    const double focus = blur.focus / 100.0, half = blur.range / 200.0;
    const double transition = std::max(0.01, blur.transition / 100.0);
    return std::clamp((std::abs(depth - focus) - half) / transition, 0.0, 1.0);
}

namespace {
// The levels the blur is made of, from the largest radius down in equal steps.
constexpr int Levels = 6;
// A level's grid holds at most this many cells, so an export's levels stay small.
constexpr double MostCells = 4e6;

double linearFromEncoded(double v) {
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
double encodedFromLinear(double v) {
    v = std::clamp(v, 0.0, 1.0);
    return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}

// The map's depth (0..1) at a point of the image, in the image's pixels, bilinearly between the
// map's pixel centers and held at its edges.
struct Depth {
    const QImage &map;
    double sx, sy;
    Depth(const QImage &m, QSize image)
        : map(m), sx(double(m.width()) / image.width()), sy(double(m.height()) / image.height()) {}
    double at(double x, double y) const {
        const double fx = std::clamp(x * sx - 0.5, 0.0, double(map.width() - 1));
        const double fy = std::clamp(y * sy - 0.5, 0.0, double(map.height() - 1));
        const int x0 = int(fx), y0 = int(fy);
        const int x1 = std::min(x0 + 1, map.width() - 1), y1 = std::min(y0 + 1, map.height() - 1);
        const double tx = fx - x0, ty = fy - y0;
        const uchar *a = map.constScanLine(y0), *b = map.constScanLine(y1);
        return ((a[x0] * (1 - tx) + a[x1] * tx) * (1 - ty) + (b[x0] * (1 - tx) + b[x1] * tx) * ty) / 255.0;
    }
};

// A level: the image on a grid of cells `step` pixels a side, each cell's linear color times its
// weight and the weight (red, green, blue, weight), blurred.
struct Level {
    int step = 1;
    int width = 0, height = 0;
    std::vector<std::array<float, 4>> cells;
    // The level's color at a point of the image (its pixels), bilinearly; false where nothing
    // blurred enough reaches.
    bool at(double x, double y, std::array<float, 3> &color) const {
        const double fx = std::clamp(x / step - 0.5, 0.0, double(width - 1));
        const double fy = std::clamp(y / step - 0.5, 0.0, double(height - 1));
        const int x0 = int(fx), y0 = int(fy);
        const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const float tx = float(fx - x0), ty = float(fy - y0);
        std::array<float, 4> sum{};
        const auto add = [&](int cx, int cy, float weight) {
            const auto &cell = cells[std::size_t(cy) * width + cx];
            for (int c = 0; c < 4; ++c)
                sum[c] += cell[c] * weight;
        };
        add(x0, y0, (1 - tx) * (1 - ty));
        add(x1, y0, tx * (1 - ty));
        add(x0, y1, (1 - tx) * ty);
        add(x1, y1, tx * ty);
        if (!(sum[3] > 1e-4f))
            return false;
        for (int c = 0; c < 3; ++c)
            color[c] = sum[c] / sum[3];
        return true;
    }
};

// The least of each run of 2r + 1 values along a line of n values, `stride` apart, held at the ends
// (van Herk and Gil-Werman: three comparisons a value, whatever r).
void leastPass(quint16 *line, int n, std::ptrdiff_t stride, int r, std::vector<quint16> &scratch) {
    const int k = 2 * r + 1;
    // The line padded by r each side with its end values, in blocks of k: each value's least from its
    // block's start (ahead) and to its block's end (behind).
    const int padded = n + 2 * r, blocks = (padded + k - 1) / k;
    scratch.assign(std::size_t(blocks * k) * 3, 0);
    quint16 *values = scratch.data(), *ahead = values + blocks * k, *behind = ahead + blocks * k;
    for (int i = 0; i < blocks * k; ++i)
        values[i] = line[std::ptrdiff_t(std::clamp(i - r, 0, n - 1)) * stride];
    for (int b = 0; b < blocks; ++b) {
        const int start = b * k;
        ahead[start] = values[start];
        for (int i = 1; i < k; ++i)
            ahead[start + i] = std::min(ahead[start + i - 1], values[start + i]);
        behind[start + k - 1] = values[start + k - 1];
        for (int i = k - 2; i >= 0; --i)
            behind[start + i] = std::min(behind[start + i + 1], values[start + i]);
    }
    // The run centered at i (padded at i + r) spans padded i .. i + 2r.
    for (int i = 0; i < n; ++i)
        line[std::ptrdiff_t(i) * stride] = std::min(behind[i], ahead[i + k - 1]);
}

// One pass of a box of radius r along a line of n values, `stride` apart, held at the ends.
void boxPass(std::array<float, 4> *line, int n, std::ptrdiff_t stride, int r, std::vector<std::array<float, 4>> &scratch) {
    scratch.resize(std::size_t(n));
    for (int i = 0; i < n; ++i)
        scratch[std::size_t(i)] = line[i * stride];
    std::array<float, 4> sum{};
    const auto value = [&](int i) -> const std::array<float, 4> & {
        return scratch[std::size_t(std::clamp(i, 0, n - 1))];
    };
    for (int i = -r; i <= r; ++i)
        for (int c = 0; c < 4; ++c)
            sum[c] += value(i)[c];
    const float scale = 1.0f / float(2 * r + 1);
    for (int i = 0; i < n; ++i) {
        for (int c = 0; c < 4; ++c)
            line[i * stride][c] = sum[c] * scale;
        for (int c = 0; c < 4; ++c)
            sum[c] += value(i + r + 1)[c] - value(i - r)[c];
    }
}

// Three box passes each way: close to a Gaussian of deviation sigma (in cells).
void blurLevel(Level &level, double sigma) {
    // Three passes of radius b have a variance of ((2b + 1)^2 - 1) / 4.
    const int b = std::max(0, int(std::lround((std::sqrt(4 * sigma * sigma + 1) - 1) / 2)));
    if (b == 0)
        return;
    for (int pass = 0; pass < 3; ++pass) {
        inBands(level.height, [&](int first, int last) {
            std::vector<std::array<float, 4>> scratch;
            for (int y = first; y < last; ++y)
                boxPass(level.cells.data() + std::size_t(y) * level.width, level.width, 1, b, scratch);
        });
        inBands(level.width, [&](int first, int last) {
            std::vector<std::array<float, 4>> scratch;
            for (int x = first; x < last; ++x)
                boxPass(level.cells.data() + x, level.height, level.width, b, scratch);
        });
    }
}

template <typename P>
void blurPixels(QImage &image, const Adjustments::LensBlur &blur) {
    const int width = image.width(), height = image.height();
    const double longest = std::max(width, height);
    const double largest = blur.amount / 100.0 * MaxRadius * longest;
    if (largest < 0.5)
        return;
    const Depth depth(blur.map, image.size());
    // With brushes (slice 2), each pixel's strength, the depth's changed by them, and the least of it
    // within one map pixel around, on a 0..65535 scale: a cell gathers by that, as below by the map's.
    const bool brushed = blur.brushed();
    std::vector<quint16> strengthOf, leastOf;
    if (brushed) {
        const auto focused = masks::brushWeights(blur.focusBrush, image.size());
        const auto blurred = masks::brushWeights(blur.blurBrush, image.size());
        strengthOf.resize(std::size_t(width) * height);
        inBands(height, [&](int first, int last) {
            for (int y = first; y < last; ++y)
                for (int x = 0; x < width; ++x) {
                    double s = strength(blur, depth.at(x + 0.5, y + 0.5));
                    s += (1 - s) * blurred(x, y);
                    s *= 1 - focused(x, y);
                    strengthOf[std::size_t(y) * width + x] = quint16(std::lround(std::clamp(s, 0.0, 1.0) * 65535));
                }
        });
        leastOf = strengthOf;
        const int reach = int(std::ceil(std::max(1 / depth.sx, 1 / depth.sy)));
        inBands(height, [&](int first, int last) {
            std::vector<quint16> scratch;
            for (int y = first; y < last; ++y)
                leastPass(leastOf.data() + std::size_t(y) * width, width, 1, reach, scratch);
        });
        inBands(width, [&](int first, int last) {
            std::vector<quint16> scratch;
            for (int x = first; x < last; ++x)
                leastPass(leastOf.data() + x, height, width, reach, scratch);
        });
    }
    // Each map value's strength, and the least of them over the map's pixels around a cell, one map
    // pixel beyond it: a cell gathers only if all of that is blurred, so an edge between sharp and
    // blurred, soft in the map, never spreads the sharp side into the blur.
    std::array<double, 256> strengths{};
    for (int v = 0; v < 256; ++v)
        strengths[std::size_t(v)] = strength(blur, v / 255.0);
    const auto leastAround = [&](int x0, int y0, int x1, int y1) {
        if (brushed) {
            quint16 least = 65535;
            for (int y = y0; y < y1; ++y) {
                const quint16 *line = leastOf.data() + std::size_t(y) * width;
                least = std::min(least, *std::min_element(line + x0, line + x1));
            }
            return least / 65535.0;
        }
        const int mx0 = std::max(0, int(x0 * depth.sx) - 1), my0 = std::max(0, int(y0 * depth.sy) - 1);
        const int mx1 = std::min(blur.map.width() - 1, int((x1 - 1) * depth.sx) + 1);
        const int my1 = std::min(blur.map.height() - 1, int((y1 - 1) * depth.sy) + 1);
        double least = 1;
        for (int my = my0; my <= my1; ++my) {
            const uchar *line = blur.map.constScanLine(my);
            for (int mx = mx0; mx <= mx1; ++mx)
                least = std::min(least, strengths[line[mx]]);
        }
        return least;
    };
    // Linear light for each stored value.
    std::vector<float> linear(std::size_t(P::max) + 1);
    for (int v = 0; v <= P::max; ++v)
        linear[std::size_t(v)] = float(linearFromEncoded(double(v) / P::max));
    // Detached here, once: scanLine() on a shared image from many threads would race to copy it.
    image.detach();
    const auto row = [&](int y) { return reinterpret_cast<typename P::Pixel *>(image.scanLine(y)); };
    const auto constRow = [&](int y) { return reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y)); };
    const double step = largest / Levels;

    std::vector<Level> levels(Levels + 1);
    for (int k = 1; k <= Levels; ++k) {
        const double radius = step * k;
        Level &level = levels[std::size_t(k)];
        level.step = std::max({1, int(radius / 4), int(std::ceil(std::sqrt(double(width) * height / MostCells)))});
        level.width = (width + level.step - 1) / level.step;
        level.height = (height + level.step - 1) / level.step;
        level.cells.assign(std::size_t(level.width) * level.height, {0, 0, 0, 0});
        // Each cell: its pixels' average linear color, weighted by how blurred the cell's depth is
        // against this level, so sharp cells don't spread.
        inBands(level.height, [&](int first, int last) {
            for (int cy = first; cy < last; ++cy) {
                const int y0 = cy * level.step, y1 = std::min(height, y0 + level.step);
                for (int cx = 0; cx < level.width; ++cx) {
                    const int x0 = cx * level.step, x1 = std::min(width, x0 + level.step);
                    const double own = leastAround(x0, y0, x1, y1) * largest;
                    const float weight = float(std::pow(std::clamp(own / radius, 0.0, 1.0), 2.0));
                    auto &cell = level.cells[std::size_t(cy) * level.width + cx];
                    if (weight <= 0)
                        continue;
                    // Weighted by alpha too (review of #227): a transparent pixel's hidden color
                    // doesn't darken the blur beside it.
                    std::array<double, 4> sum{};
                    for (int y = y0; y < y1; ++y) {
                        const auto *pixels = constRow(y);
                        for (int x = x0; x < x1; ++x) {
                            const double alpha = double(P::alpha(pixels[x])) / P::max;
                            sum[0] += linear[std::size_t(P::red(pixels[x]))] * alpha;
                            sum[1] += linear[std::size_t(P::green(pixels[x]))] * alpha;
                            sum[2] += linear[std::size_t(P::blue(pixels[x]))] * alpha;
                            sum[3] += alpha;
                        }
                    }
                    const double count = double(x1 - x0) * (y1 - y0);
                    for (int c = 0; c < 4; ++c)
                        cell[c] = float(sum[std::size_t(c)] / count) * weight;
                }
            }
        });
        blurLevel(level, radius / 2 / level.step);
    }

    // Each pixel between the two levels around its own blur; level 0 is the pixel itself.
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *pixels = row(y);
            for (int x = 0; x < width; ++x) {
                const double radius = (brushed ? strengthOf[std::size_t(y) * width + x] / 65535.0
                                               : strength(blur, depth.at(x + 0.5, y + 0.5))) *
                                      largest;
                if (radius < 0.25)
                    continue;
                const double position = std::min(radius / step, double(Levels));
                const int below = std::min(int(position), Levels - 1);
                const float t = float(position - below);
                const std::array<float, 3> own{linear[std::size_t(P::red(pixels[x]))],
                                               linear[std::size_t(P::green(pixels[x]))],
                                               linear[std::size_t(P::blue(pixels[x]))]};
                std::array<float, 3> low = own, high = own;
                if (below > 0 && !levels[std::size_t(below)].at(x + 0.5, y + 0.5, low))
                    low = own;
                if (!levels[std::size_t(below + 1)].at(x + 0.5, y + 0.5, high))
                    high = low;
                const auto encode = [&](int c) {
                    const double value = low[std::size_t(c)] * (1 - t) + high[std::size_t(c)] * t;
                    return int(std::lround(encodedFromLinear(value) * P::max));
                };
                pixels[x] = P::make(encode(0), encode(1), encode(2), P::alpha(pixels[x]));
            }
        }
    });
}
}  // namespace

void apply(QImage &image, const Adjustments::LensBlur &blur) {
    if (image.isNull() || !blur.active())
        return;
    if (image.depth() >= 64)
        blurPixels<Pixels16>(image, blur);
    else
        blurPixels<Pixels8>(image, blur);
}

}  // namespace lensblur
