#pragma once

#include "perspective.h"

#include <QImage>
#include <QList>
#include <optional>

// Automatic Upright (issue #241): the Straighten and the Vertical and Horizontal perspective that make
// the straight lines found in a photo upright and level, solved as Guided solves drawn lines
// (solveGuides). Only those three values are stored, as Auto tone stores its controls: never the mode.
namespace upright {

enum class Mode {
    // Balanced: Straighten from every line found, and each perspective tilt its lines can tell (two
    // of a kind lying apart), but at most autoPerspectiveLimit either way; a tilt that would go
    // further stops there and the rest is solved around it.
    Auto = 0,
    // Straighten only, from the near-level lines; both perspectives 0.
    Level = 1,
    // Straighten and Vertical, from the near-upright and near-level lines; Horizontal 0. Needs two
    // near-upright lines lying apart.
    Vertical = 2,
    // Straighten, Vertical, and Horizontal, however strong. Needs two near-upright and two near-level
    // lines, each pair lying apart.
    Full = 3,
};
inline constexpr int autoPerspectiveLimit = 50;

// The photo Upright measures: original corrected for its lens (the profile and the manual
// distortion, issue #18), so a lens's curved lines are straight, then turned and flipped as edits
// say; never straightened or tilted, so the same photo always gives the same lines, whatever warp
// it has already.
QImage measuredPhoto(const QImage &original, const Adjustments &edits);

// The straight lines in photo, in its pixels, found with OpenCV on a copy at most 1024 pixels on
// its long edge: Canny edges of each channel, the probabilistic Hough transform, and each line
// fitted again to its edge's pixels by least squares. Each is at least 6% of that edge long and
// within 30 degrees of upright or level, at most 32 of each kind, longest first; its weight is its
// length over the longest's. The same pixels always give the same lines.
QList<GuideLine> findLines(const QImage &photo);

// The warp, from no warp, that mode makes of photo's lines, as findLines finds them; nothing when
// the mode has no usable lines (see Mode).
std::optional<PhotoWarp> solve(const QImage &photo, Mode mode);

}  // namespace upright
