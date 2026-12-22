#include "designtokens.h"

#include <algorithm>
#include <cmath>

namespace {

QColor gray(int value, int alpha = 255) { return QColor(value, value, value, alpha); }

// The share of `over` mixed into `base`, 0 to 1.
QColor mixed(const QColor &base, const QColor &over, double share) {
    const auto channel = [share](int from, int to) { return qRound(from + (to - from) * share); };
    return QColor(channel(base.red(), over.red()), channel(base.green(), over.green()),
                  channel(base.blue(), over.blue()));
}

QColor withAlpha(QColor color, int alpha) {
    color.setAlpha(alpha);
    return color;
}

// Black or white, whichever reads on the colour.
QColor readableOn(const QColor &color) {
    return relativeLuminance(color) > .179 ? QColor(Qt::black) : QColor(Qt::white);
}

} // namespace

double relativeLuminance(const QColor &color) {
    const auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    return .2126 * linear(color.redF()) + .7152 * linear(color.greenF()) + .0722 * linear(color.blueF());
}

double contrastRatio(const QColor &a, const QColor &b) {
    const auto [darker, lighter] = std::minmax({relativeLuminance(a), relativeLuminance(b)});
    return (lighter + .05) / (darker + .05);
}

// Every pair the UI uses is held to WCAG 2.2 by tests/theme_tests.cpp.
DesignTokens DesignTokens::photoLabDark() {
    DesignTokens tokens;
    tokens.accent = QColor(0xFF, 0xD6, 0x0A);

    auto &surface = tokens.surface;
    surface.window = gray(0x1c);
    surface.panel = gray(0x24);
    surface.canvas = gray(0x1a);
    surface.dialog = gray(0x24);
    surface.card = gray(0x2a);
    surface.menu = gray(0x2a);
    surface.raised = gray(0x2e);
    surface.sunken = gray(0x14);
    surface.hover = gray(0x3a);
    surface.pressed = gray(0x44);
    surface.selected = gray(0x34);
    surface.caption = gray(0x1c, 0xcc);
    surface.scrim = gray(0x00, 0x88);
    surface.clear = Qt::transparent;

    tokens.text.primary = gray(0xf0);
    tokens.text.secondary = gray(0xb8);
    tokens.text.disabled = gray(0x78);
    tokens.text.onAccent = Qt::black;

    tokens.border.subtle = gray(0x3a);
    tokens.border.control = gray(0x94);
    tokens.border.hover = gray(0xc8);
    tokens.border.disabled = gray(0x4c);

    tokens.focus.ring = tokens.accent;
    tokens.focus.onAccent = Qt::black;

    tokens.state.accentHover = QColor(0xFF, 0xE0, 0x4D);
    tokens.state.accentPressed = QColor(0xE0, 0xBC, 0x08);
    tokens.state.track = gray(0x74);
    tokens.state.trackFill = tokens.accent;
    tokens.state.thumb = gray(0xdc);
    tokens.state.thumbHover = Qt::white;
    tokens.state.thumbPressed = tokens.accent;
    tokens.state.thumbBorder = surface.sunken;
    return tokens;
}

DesignTokens DesignTokens::fromPalette(const QColor &background, const QColor &foreground, const QColor &accent,
                                       bool light, int rounding) {
    const auto tint = [&](double share) { return mixed(background, foreground, share); };
    DesignTokens tokens;
    tokens.light = light;
    tokens.accent = accent;

    auto &surface = tokens.surface;
    surface.window = background;
    surface.panel = tint(.05);
    surface.canvas = tint(.05);
    surface.dialog = background;
    surface.card = tint(.05);
    surface.menu = tint(.05);
    surface.raised = tint(.05);
    surface.sunken = background;
    surface.hover = tint(.18);
    surface.pressed = tint(.24);
    surface.selected = tint(.14);
    surface.caption = withAlpha(background, 0xcc);
    surface.scrim = gray(0x00, 0x88);
    surface.clear = Qt::transparent;

    tokens.text.primary = foreground;
    tokens.text.secondary = tint(.8);
    tokens.text.disabled = tint(.5);
    tokens.text.onAccent = readableOn(accent);

    tokens.border.subtle = tint(.18);
    tokens.border.control = tint(.5);
    tokens.border.hover = tint(.75);
    tokens.border.disabled = tint(.18);

    tokens.focus.ring = accent;
    tokens.focus.onAccent = tokens.text.onAccent;

    tokens.state.accentHover = mixed(accent, foreground, .15);
    tokens.state.accentPressed = mixed(accent, background, .15);
    tokens.state.track = tint(.4);
    tokens.state.trackFill = accent;
    tokens.state.thumb = tint(.85);
    tokens.state.thumbHover = foreground;
    tokens.state.thumbPressed = accent;
    tokens.state.thumbBorder = background;

    tokens.radii.small = std::min(rounding, RadiusTokens().small);
    tokens.radii.control = rounding;
    tokens.radii.dialog = rounding;
    return tokens;
}

PhotoTokens photoTokens() {
    PhotoTokens photo;
    photo.mixerRed = QColor(0xe0, 0x40, 0x3a);
    photo.mixerOrange = QColor(0xec, 0x8a, 0x2e);
    photo.mixerYellow = QColor(0xe6, 0xcf, 0x3a);
    photo.mixerGreen = QColor(0x52, 0xb6, 0x49);
    photo.mixerAqua = QColor(0x3a, 0xc3, 0xc0);
    photo.mixerBlue = QColor(0x3f, 0x6f, 0xe0);
    photo.mixerPurple = QColor(0x8a, 0x4f, 0xd8);
    photo.mixerMagenta = QColor(0xd5, 0x48, 0xb8);
    photo.swatchBorder = gray(0x94);

    photo.curveRed = QColor(0xe5, 0x48, 0x4d);
    photo.curveGreen = QColor(0x46, 0xa7, 0x58);
    photo.curveBlue = QColor(0x3e, 0x83, 0xf8);
    photo.scopeRed = QColor(0xe0, 0x40, 0x40);
    photo.scopeGreen = QColor(0x40, 0xc0, 0x50);
    photo.scopeBlue = QColor(0x40, 0x70, 0xf0);

    photo.cropShade = gray(0x00, 0x99);
    photo.cropFrame = gray(0xff, 0xdd);
    photo.cropGuide = gray(0xff, 0x99);
    photo.cropHandle = gray(0xff);
    photo.cropLine = QColor(0x4f, 0xc3, 0xf7);
    photo.cropDrawnLine = QColor(0xff, 0xd5, 0x4f);

    photo.outlineDark = gray(0x00, 0x99);
    photo.outlineLight = gray(0xff);
    photo.handleFill = gray(0xff);
    photo.handleBorder = gray(0x00);
    photo.handleHalo = gray(0x00, 0x80);
    photo.boxShade = gray(0x00, 0x59);
    photo.redEye = QColor(0xff, 0x8a, 0x80);
    photo.petEye = QColor(0xff, 0xd5, 0x4f);

    photo.brushFocus = QColor(60, 200, 90, 0x59);
    photo.brushBlur = QColor(240, 140, 40, 0x59);
    photo.brushErase = gray(200, 0x59);

    photo.clippedHighlights = QColor(255, 40, 40);
    photo.clippedShadows = QColor(40, 110, 255);
    photo.clippedBoth = QColor(170, 60, 220);
    return photo;
}
