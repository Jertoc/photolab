#pragma once

#include <QImage>
#include <array>

// What the edited photo's scopes show (issue #20), read from the preview as shown: never part of
// any export.
struct ScopeReading {
    static constexpr int Bins = 64;
    // The vectorscope's cells on each side; the middle one holds neutral colors.
    static constexpr int ScopeSide = 65;
    // Pixels per histogram bin, at most this many samples, before normalizing.
    std::array<int, Bins> luminance{}, red{}, green{}, blue{};
    // Samples by color difference, as Cb and Cr (BT.601, which keeps both within ±128 for 8-bit
    // colors): column by Cb, row by Cr upward, the 256 values of each split evenly among the cells.
    // A pixel's angle from the middle is its hue, its distance its saturation.
    std::array<int, ScopeSide * ScopeSide> vectorscope{};
    // Over every pixel: a highlight is clipped when any channel is at its maximum, a shadow when any
    // is at 0.
    qint64 pixels = 0;
    qint64 clippedHighlights = 0;
    qint64 clippedShadows = 0;
};

// The readings of an 8-bit or 16-bit image (at 16 bits, 65535 and 0 clip); transparent pixels are
// left out. The histograms and vectorscope take every pixel up to about maxSamples, and every n-th
// pixel along each axis beyond, about maxSamples (more for a very long, thin image); clipping still
// looks at every pixel.
ScopeReading readScopes(const QImage &image, int maxSamples = 250000);

// The image's clipped pixels as a transparent overlay of its size: highlights red, shadows blue,
// both purple. Shows on the preview only; no export draws it.
QImage clippingOverlay(const QImage &image);
