#pragma once

#include <QColor>
#include <QObject>

// Photo Lab's design tokens (issue #253): the one place that names colours, spacing, corner radii, and
// type. They are grouped by role rather than by colour, so another theme only fills in other values.
// QML reads them through Theme, as in theme.surface.panel; docs/architecture.md describes the roles.

// What things are drawn on. In the default theme every one is a neutral gray, so nothing around the
// photo tints how its colours look.
struct SurfaceTokens {
    Q_GADGET
    Q_PROPERTY(QColor window MEMBER window)
    Q_PROPERTY(QColor panel MEMBER panel)
    Q_PROPERTY(QColor canvas MEMBER canvas)
    Q_PROPERTY(QColor dialog MEMBER dialog)
    Q_PROPERTY(QColor card MEMBER card)
    Q_PROPERTY(QColor menu MEMBER menu)
    Q_PROPERTY(QColor raised MEMBER raised)
    Q_PROPERTY(QColor sunken MEMBER sunken)
    Q_PROPERTY(QColor hover MEMBER hover)
    Q_PROPERTY(QColor pressed MEMBER pressed)
    Q_PROPERTY(QColor selected MEMBER selected)
    Q_PROPERTY(QColor caption MEMBER caption)
    Q_PROPERTY(QColor scrim MEMBER scrim)
    Q_PROPERTY(QColor clear MEMBER clear)

public:
    QColor window;   // The window, with the toolbar and the filmstrip on it.
    QColor panel;    // The panels beside the photo.
    QColor canvas;   // Around the photo.
    QColor dialog;
    QColor card;     // Library and filmstrip tiles, keyword chips.
    QColor menu;     // Menus and open lists.
    QColor raised;   // Buttons and combo boxes at rest.
    QColor sunken;   // Text fields, check boxes, the curve, and the scopes.
    QColor hover;
    QColor pressed;
    QColor selected; // The chosen row, tab, or checked button.
    QColor caption;  // Behind a caption laid over a photo; partly transparent.
    QColor scrim;    // Over the window behind a dialog; partly transparent.
    QColor clear;    // Nothing drawn.
};

struct TextTokens {
    Q_GADGET
    Q_PROPERTY(QColor primary MEMBER primary)
    Q_PROPERTY(QColor secondary MEMBER secondary)
    Q_PROPERTY(QColor disabled MEMBER disabled)
    Q_PROPERTY(QColor onAccent MEMBER onAccent)

public:
    QColor primary;
    QColor secondary; // Explanations, headings of groups, and slider values.
    QColor disabled;
    QColor onAccent;
};

struct BorderTokens {
    Q_GADGET
    Q_PROPERTY(QColor subtle MEMBER subtle)
    Q_PROPERTY(QColor control MEMBER control)
    Q_PROPERTY(QColor hover MEMBER hover)
    Q_PROPERTY(QColor disabled MEMBER disabled)

public:
    QColor subtle;  // Decorative: separators and the edges of panels and tiles.
    QColor control; // The edge that shows where a control is.
    QColor hover;   // The same edge under the pointer, for the fields that take typing.
    QColor disabled;
};

struct FocusTokens {
    Q_GADGET
    Q_PROPERTY(QColor ring MEMBER ring)
    Q_PROPERTY(QColor onAccent MEMBER onAccent)
    Q_PROPERTY(int width MEMBER width)

public:
    QColor ring;
    QColor onAccent; // Inside a control filled with the accent, where the ring wouldn't show.
    int width = 2;
};

struct StateTokens {
    Q_GADGET
    Q_PROPERTY(QColor accentHover MEMBER accentHover)
    Q_PROPERTY(QColor accentPressed MEMBER accentPressed)
    Q_PROPERTY(QColor track MEMBER track)
    Q_PROPERTY(QColor trackFill MEMBER trackFill)
    Q_PROPERTY(QColor thumb MEMBER thumb)
    Q_PROPERTY(QColor thumbHover MEMBER thumbHover)
    Q_PROPERTY(QColor thumbPressed MEMBER thumbPressed)
    Q_PROPERTY(QColor thumbBorder MEMBER thumbBorder)

public:
    QColor accentHover;
    QColor accentPressed;
    QColor track;       // A slider's groove.
    QColor trackFill;   // Its chosen part.
    QColor thumb;
    QColor thumbHover;
    QColor thumbPressed;
    QColor thumbBorder; // Sets the thumb apart from both parts of the groove.
};

// Colours that mean something about the photo. They lie over or stand for the photo, so they don't
// follow the theme.
struct PhotoTokens {
    Q_GADGET
    Q_PROPERTY(QColor mixerRed MEMBER mixerRed)
    Q_PROPERTY(QColor mixerOrange MEMBER mixerOrange)
    Q_PROPERTY(QColor mixerYellow MEMBER mixerYellow)
    Q_PROPERTY(QColor mixerGreen MEMBER mixerGreen)
    Q_PROPERTY(QColor mixerAqua MEMBER mixerAqua)
    Q_PROPERTY(QColor mixerBlue MEMBER mixerBlue)
    Q_PROPERTY(QColor mixerPurple MEMBER mixerPurple)
    Q_PROPERTY(QColor mixerMagenta MEMBER mixerMagenta)
    Q_PROPERTY(QColor swatchBorder MEMBER swatchBorder)
    Q_PROPERTY(QColor curveRed MEMBER curveRed)
    Q_PROPERTY(QColor curveGreen MEMBER curveGreen)
    Q_PROPERTY(QColor curveBlue MEMBER curveBlue)
    Q_PROPERTY(QColor scopeRed MEMBER scopeRed)
    Q_PROPERTY(QColor scopeGreen MEMBER scopeGreen)
    Q_PROPERTY(QColor scopeBlue MEMBER scopeBlue)
    Q_PROPERTY(QColor cropShade MEMBER cropShade)
    Q_PROPERTY(QColor cropFrame MEMBER cropFrame)
    Q_PROPERTY(QColor cropGuide MEMBER cropGuide)
    Q_PROPERTY(QColor cropHandle MEMBER cropHandle)
    Q_PROPERTY(QColor cropLine MEMBER cropLine)
    Q_PROPERTY(QColor cropDrawnLine MEMBER cropDrawnLine)
    Q_PROPERTY(QColor outlineDark MEMBER outlineDark)
    Q_PROPERTY(QColor outlineLight MEMBER outlineLight)
    Q_PROPERTY(QColor handleFill MEMBER handleFill)
    Q_PROPERTY(QColor handleBorder MEMBER handleBorder)
    Q_PROPERTY(QColor handleHalo MEMBER handleHalo)
    Q_PROPERTY(QColor boxShade MEMBER boxShade)
    Q_PROPERTY(QColor redEye MEMBER redEye)
    Q_PROPERTY(QColor petEye MEMBER petEye)
    Q_PROPERTY(QColor brushFocus MEMBER brushFocus)
    Q_PROPERTY(QColor brushBlur MEMBER brushBlur)
    Q_PROPERTY(QColor brushErase MEMBER brushErase)
    Q_PROPERTY(QColor clippedHighlights MEMBER clippedHighlights)
    Q_PROPERTY(QColor clippedShadows MEMBER clippedShadows)
    Q_PROPERTY(QColor clippedBoth MEMBER clippedBoth)

public:
    // The colour mixer's bands.
    QColor mixerRed, mixerOrange, mixerYellow, mixerGreen, mixerAqua, mixerBlue, mixerPurple, mixerMagenta;
    QColor swatchBorder;
    // The tone curve's channels, and the histogram's and waveform's.
    QColor curveRed, curveGreen, curveBlue;
    QColor scopeRed, scopeGreen, scopeBlue;
    // The crop box, its guide, the line being drawn, and Guided's lines.
    QColor cropShade, cropFrame, cropGuide, cropHandle, cropLine, cropDrawnLine;
    // Mask, brush, box, and spot outlines are a light line over a wider dark one, to show on any photo.
    QColor outlineDark, outlineLight;
    QColor handleFill, handleBorder, handleHalo;
    QColor boxShade;
    QColor redEye, petEye;
    // Lens blur's brush strokes.
    QColor brushFocus, brushBlur, brushErase;
    // The clipping overlay, drawn by imaging/scopes.cpp in these same colours (theme_tests compares them).
    QColor clippedHighlights, clippedShadows, clippedBoth;
};

struct SpacingTokens {
    Q_GADGET
    Q_PROPERTY(int xs MEMBER xs)
    Q_PROPERTY(int s MEMBER s)
    Q_PROPERTY(int m MEMBER m)
    Q_PROPERTY(int l MEMBER l)
    Q_PROPERTY(int xl MEMBER xl)

public:
    int xs = 2;
    int s = 4;
    int m = 8;
    int l = 12;
    int xl = 16;
};

struct RadiusTokens {
    Q_GADGET
    Q_PROPERTY(int small MEMBER small)
    Q_PROPERTY(int control MEMBER control)
    Q_PROPERTY(int dialog MEMBER dialog)

public:
    int small = 3;   // Check boxes and colour swatches.
    int control = 6; // Buttons, fields, tiles, panels, and menus.
    int dialog = 10;
};

// At most five sizes, in pixels.
struct FontSizeTokens {
    Q_GADGET
    Q_PROPERTY(int caption MEMBER caption)
    Q_PROPERTY(int label MEMBER label)
    Q_PROPERTY(int body MEMBER body)
    Q_PROPERTY(int heading MEMBER heading)
    Q_PROPERTY(int title MEMBER title)

public:
    int caption = 11; // Under thumbnails.
    int label = 12;   // Tabs in the narrow panel.
    int body = 14;    // Everything else.
    int heading = 20; // Dialog titles and the empty window's message.
    int title = 24;   // The app's name.
};

struct FontWeightTokens {
    Q_GADGET
    Q_PROPERTY(int regular MEMBER regular)
    Q_PROPERTY(int strong MEMBER strong)

public:
    int regular = 400;
    int strong = 600;
};

// How long the interface's own motion lasts, in milliseconds (issue #255). Nothing moves the photo, a
// slider's value, or the preview, so no token is for those.
struct MotionTokens {
    Q_GADGET
    Q_PROPERTY(int feedback MEMBER feedback)
    Q_PROPERTY(int reveal MEMBER reveal)
    Q_PROPERTY(int busy MEMBER busy)

public:
    int feedback = 80; // Hover and press; at most 100.
    int reveal = 140;  // Panels, sections, and menus; 120 to 200.
    int busy = 900;    // A turn of the busy indicator, which moves nothing else.

    // Everything at once, for reduced motion.
    static MotionTokens none() {
        MotionTokens motion;
        motion.feedback = motion.reveal = motion.busy = 0;
        return motion;
    }
};

struct DesignTokens {
    bool light = false;
    QColor accent;
    SurfaceTokens surface;
    TextTokens text;
    BorderTokens border;
    FocusTokens focus;
    StateTokens state;
    RadiusTokens radii;

    // Photo Lab's own theme: dark and neutral gray.
    static DesignTokens photoLabDark();
    // The same roles from another palette, such as Omarchy's, with one rounding for every corner.
    static DesignTokens fromPalette(const QColor &background, const QColor &foreground, const QColor &accent,
                                    bool light, int rounding);
};

PhotoTokens photoTokens();

// WCAG 2.2's relative luminance, and the contrast ratio (1 to 21) of two opaque colours.
double relativeLuminance(const QColor &color);
double contrastRatio(const QColor &a, const QColor &b);
