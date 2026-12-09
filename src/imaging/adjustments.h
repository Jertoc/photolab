#pragma once

#include <QRect>
#include <array>

struct Adjustments {
    enum Control {
        Exposure, Contrast, Highlights, Shadows, Saturation, Warmth,
        Texture, Clarity, Dehaze, Vignette, Grain, Glow, Count
    };
    static int minimum(Control control);
    static int maximum(Control control);
    std::array<int, Count> values{};
    int rotation = 0;
    QRect crop;  // Full-resolution pixels after rotation. An empty rectangle means the full photo.

    bool operator==(const Adjustments &other) const {
        return values == other.values && rotation == other.rotation && crop == other.crop;
    }
};
