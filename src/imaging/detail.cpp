// Detail (issue #19): color noise reduction, then luminance noise reduction, then sharpening, measured
// in full-resolution pixels so the 1:1 view and an export agree, and a smaller preview shows them at
// its scale. Each step reads the image into float planes in 8-bit units, so both depths behave alike,
// and writes the result back once; the planes are read only while writing, so bands in parallel give
// the same pixels as one thread.
#include "detail.h"

#include "bands.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
using Plane = std::vector<float>;

// qGray's weights, which the pixel code uses for gray everywhere.
constexpr float redWeight = 11.0f / 32, greenWeight = 16.0f / 32, blueWeight = 5.0f / 32;

template <typename P>
float channel(int stored) {
    return float(stored / P::unit);
}

template <typename P>
int stored(float value) {
    return std::clamp(int(std::lround(value * P::unit)), 0, P::max);
}

template <typename P>
float luma(typename P::Pixel pixel) {
    return redWeight * channel<P>(P::red(pixel)) + greenWeight * channel<P>(P::green(pixel)) +
           blueWeight * channel<P>(P::blue(pixel));
}

template <typename P>
const typename P::Pixel *row(const QImage &image, int y) {
    return reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y));
}

// A row to write. The image is detached before any band starts (see detailPixels): scanLine() would
// detach a shared image, and several threads detaching at once lose each other's writes.
template <typename P>
typename P::Pixel *writableRow(uchar *bits, qsizetype bytesPerLine, int y) {
    return reinterpret_cast<typename P::Pixel *>(bits + y * bytesPerLine);
}

// A normalized Gaussian of sigma pixels, from its center out; just the center when sigma is too small
// to reach a neighbor.
std::vector<float> gaussianKernel(double sigma) {
    const int radius = sigma < 0.2 ? 0 : int(std::ceil(3 * sigma));
    std::vector<float> kernel(radius + 1);
    double sum = 0;
    for (int i = 0; i <= radius; ++i) {
        kernel[i] = radius ? float(std::exp(-i * i / (2 * sigma * sigma))) : 1.0f;
        sum += i ? 2 * kernel[i] : kernel[i];
    }
    for (auto &weight : kernel)
        weight = float(weight / sum);
    return kernel;
}

// Blurs plane (width by height) in place with a Gaussian of sigma, edges extended.
void blur(Plane &plane, int width, int height, double sigma) {
    const auto kernel = gaussianKernel(sigma);
    const int radius = int(kernel.size()) - 1;
    if (!radius)
        return;
    inBands(height, [&](int first, int last) {
        std::vector<float> line(width);
        for (int y = first; y < last; ++y) {
            float *target = plane.data() + qsizetype(y) * width;
            std::copy(target, target + width, line.begin());
            for (int x = 0; x < width; ++x) {
                float sum = kernel[0] * line[x];
                for (int i = 1; i <= radius; ++i)
                    sum += kernel[i] * (line[std::max(0, x - i)] + line[std::min(width - 1, x + i)]);
                target[x] = sum;
            }
        }
    });
    // Columns in bands of 32, each copied out so the pass reads only the unblurred values.
    inBands(width, [&](int first, int last) {
        const int columns = last - first;
        std::vector<float> strip(qsizetype(columns) * height);
        for (int y = 0; y < height; ++y)
            std::copy_n(plane.data() + qsizetype(y) * width + first, columns, strip.data() + qsizetype(y) * columns);
        for (int y = 0; y < height; ++y) {
            float *target = plane.data() + qsizetype(y) * width + first;
            const float *center = strip.data() + qsizetype(y) * columns;
            for (int c = 0; c < columns; ++c)
                target[c] = kernel[0] * center[c];
            for (int i = 1; i <= radius; ++i) {
                const float *above = strip.data() + qsizetype(std::max(0, y - i)) * columns;
                const float *below = strip.data() + qsizetype(std::min(height - 1, y + i)) * columns;
                for (int c = 0; c < columns; ++c)
                    target[c] += kernel[i] * (above[c] + below[c]);
            }
        }
    });
}

template <typename P>
Plane lumaPlane(const QImage &image) {
    const int width = image.width();
    Plane plane(qsizetype(width) * image.height());
    inBands(image.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const auto *pixels = row<P>(image, y);
            float *target = plane.data() + qsizetype(y) * width;
            for (int x = 0; x < width; ++x)
                target[x] = luma<P>(pixels[x]);
        }
    });
    return plane;
}

// How steep the plane is at a pixel, in 8-bit units per pixel: half the central differences.
float slope(const Plane &plane, int width, int height, int x, int y) {
    const float *line = plane.data() + qsizetype(y) * width;
    const float dx = line[std::min(width - 1, x + 1)] - line[std::max(0, x - 1)];
    const float dy = plane[qsizetype(std::min(height - 1, y + 1)) * width + x] -
                     plane[qsizetype(std::max(0, y - 1)) * width + x];
    return 0.5f * std::sqrt(dx * dx + dy * dy);
}

// Adds delta(x, y), in 8-bit units, to each channel: a change of luminance alone.
template <typename P, typename Delta>
void addToLuma(QImage &image, const Delta &delta) {
    uchar *bits = image.bits();
    const qsizetype bytesPerLine = image.bytesPerLine();
    inBands(image.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *pixels = writableRow<P>(bits, bytesPerLine, y);
            for (int x = 0; x < image.width(); ++x) {
                const auto pixel = pixels[x];
                const float change = delta(x, y);
                pixels[x] = P::make(stored<P>(channel<P>(P::red(pixel)) + change),
                                    stored<P>(channel<P>(P::green(pixel)) + change),
                                    stored<P>(channel<P>(P::blue(pixel)) + change), P::alpha(pixel));
            }
        }
    });
}

// The two color differences, blue and red from luminance, blurred over a radius growing with the
// amount. A pixel keeps more of its own color where luminance has an edge, or where its color is far
// from the blurred one, as beside a color edge, so colors don't bleed across either.
template <typename P>
void reduceColorNoise(QImage &image, double amount, double scale) {
    const int width = image.width(), height = image.height();
    const Plane luminance = lumaPlane<P>(image);
    Plane blue(luminance.size()), red(luminance.size());
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const auto *pixels = row<P>(image, y);
            for (int x = 0; x < width; ++x) {
                const qsizetype i = qsizetype(y) * width + x;
                blue[i] = channel<P>(P::blue(pixels[x])) - luminance[i];
                red[i] = channel<P>(P::red(pixels[x])) - luminance[i];
            }
        }
    });
    const double sigma = scale * (1.0 + 7.0 * amount);
    blur(blue, width, height, sigma);
    blur(red, width, height, sigma);
    const float edge = 40.0f;
    uchar *bits = image.bits();
    const qsizetype bytesPerLine = image.bytesPerLine();
    // Color differences much larger than noise, in 8-bit units.
    const float distinct = float(12.0 + 28.0 * amount);
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *pixels = writableRow<P>(bits, bytesPerLine, y);
            for (int x = 0; x < width; ++x) {
                const qsizetype i = qsizetype(y) * width + x;
                const auto pixel = pixels[x];
                const float g = slope(luminance, width, height, x, y) / edge;
                const float y0 = luminance[i];
                const float b = channel<P>(P::blue(pixel)) - y0, r = channel<P>(P::red(pixel)) - y0;
                const float d = std::hypot(blue[i] - b, red[i] - r) / distinct;
                const float weight = 1.0f / ((1.0f + g * g) * (1.0f + d * d));
                const float newBlue = y0 + b + weight * (blue[i] - b);
                const float newRed = y0 + r + weight * (red[i] - r);
                // Green follows, so the luminance stays what it was.
                const float newGreen = (y0 - redWeight * newRed - blueWeight * newBlue) / greenWeight;
                pixels[x] = P::make(stored<P>(newRed), stored<P>(newGreen), stored<P>(newBlue), P::alpha(pixel));
            }
        }
    });
}

// Edge-preserving smoothing of luminance: a bilateral filter, whose neighbors count less the further
// they are and the more their luminance differs, so an edge much stronger than the noise is kept.
template <typename P>
void reduceNoise(QImage &image, double amount, double scale) {
    const int width = image.width(), height = image.height();
    const double spatial = scale * (0.7 + 1.3 * amount);
    const int radius = spatial < 0.2 ? 0 : int(std::ceil(2 * spatial));
    if (!radius)
        return;
    const double range = 1.0 + 14.0 * amount;
    // The range weight by difference, in quarters of an 8-bit level, to where it is negligible.
    constexpr int steps = 4;
    const int reach = int(std::ceil(4 * range * steps));
    std::vector<float> rangeWeight(reach + 1);
    for (int d = 0; d <= reach; ++d) {
        const double difference = double(d) / steps;
        rangeWeight[d] = float(std::exp(-difference * difference / (2 * range * range)));
    }
    std::vector<float> spatialWeight(qsizetype(2 * radius + 1) * (2 * radius + 1));
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx)
            spatialWeight[(dy + radius) * (2 * radius + 1) + dx + radius] =
                float(std::exp(-(dx * dx + dy * dy) / (2 * spatial * spatial)));
    const Plane luminance = lumaPlane<P>(image);
    Plane smoothed(luminance.size());
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            for (int x = 0; x < width; ++x) {
                const float center = luminance[qsizetype(y) * width + x];
                float sum = 0, total = 0;
                for (int dy = -radius; dy <= radius; ++dy) {
                    const float *line = luminance.data() + qsizetype(std::clamp(y + dy, 0, height - 1)) * width;
                    const float *weights = spatialWeight.data() + (dy + radius) * (2 * radius + 1) + radius;
                    for (int dx = -radius; dx <= radius; ++dx) {
                        const float value = line[std::clamp(x + dx, 0, width - 1)];
                        const int d = int(std::abs(value - center) * steps);
                        if (d > reach)
                            continue;
                        const float weight = weights[dx] * rangeWeight[d];
                        sum += weight * value;
                        total += weight;
                    }
                }
                smoothed[qsizetype(y) * width + x] = sum / total;
            }
        }
    });
    addToLuma<P>(image, [&](int x, int y) {
        const qsizetype i = qsizetype(y) * width + x;
        return smoothed[i] - luminance[i];
    });
}

// An unsharp mask on luminance: the difference from a Gaussian of the radius, times twice the amount. With
// masking, only where the blurred image is steep enough: masking 100 leaves all but strong edges.
template <typename P>
void sharpen(QImage &image, double amount, double radius, double masking, double scale) {
    const int width = image.width(), height = image.height();
    const Plane luminance = lumaPlane<P>(image);
    Plane blurred = luminance;
    blur(blurred, width, height, radius * scale);
    const float threshold = float(masking * 24.0);
    addToLuma<P>(image, [&](int x, int y) {
        const qsizetype i = qsizetype(y) * width + x;
        float mask = 1;
        if (threshold > 0) {
            const float t = std::clamp((slope(blurred, width, height, x, y) - 0.5f * threshold) / threshold, 0.0f, 1.0f);
            mask = t * t * (3 - 2 * t);
        }
        return float(2 * amount) * (luminance[i] - blurred[i]) * mask;
    });
}

template <typename P>
QImage detailPixels(QImage image, const Adjustments &edits, double scale) {
    const auto &v = edits.values;
    image.convertTo(P::max == 255 || image.hasAlphaChannel() ? P::format : P::opaqueFormat);
    if (image.isNull())
        return {};
    // Each step writes through bits() taken once, so the image is unshared before the bands start.
    image.detach();
    if (v[Adjustments::ColorNoiseReduction])
        reduceColorNoise<P>(image, v[Adjustments::ColorNoiseReduction] / 100.0, scale);
    if (v[Adjustments::NoiseReduction])
        reduceNoise<P>(image, v[Adjustments::NoiseReduction] / 100.0, scale);
    if (v[Adjustments::SharpenAmount])
        sharpen<P>(image, v[Adjustments::SharpenAmount] / 100.0,
                   Adjustments::sharpenRadiusPixels(v[Adjustments::SharpenRadius]),
                   v[Adjustments::SharpenMasking] / 100.0, scale);
    return image;
}
}  // namespace

bool hasDetail(const Adjustments &edits) {
    const auto &v = edits.values;
    return v[Adjustments::SharpenAmount] || v[Adjustments::NoiseReduction] || v[Adjustments::ColorNoiseReduction];
}

QImage applyDetail(QImage image, const Adjustments &edits, double scale) {
    if (image.isNull() || !hasDetail(edits) || !(scale > 0))
        return image;
    return isHighBitDepth(image) ? detailPixels<Pixels16>(std::move(image), edits, scale)
                                 : detailPixels<Pixels8>(std::move(image), edits, scale);
}
