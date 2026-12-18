#pragma once

#include "develop.h"

#include <QList>
#include <QPointF>

// Guided perspective and Level (issue #17 slice 3): the warp that makes lines drawn on the photo
// upright or level.
struct GuideLine {
    // In the canvas after any flip and before the warp: where the photo itself has the line.
    QPointF from;
    QPointF to;
    // Should be upright; otherwise level.
    bool upright = true;
    // How much the line counts in the solve: 1 for a line drawn, its length for one Upright found
    // (issue #241, upright.h).
    double weight = 1;
};

struct WarpAxes {
    bool straighten = true;
    bool vertical = false;
    bool horizontal = false;
};

// The whole-number warp, from start on the axes given and start's elsewhere, that brings the lines
// nearest upright and level: the least squares of their slopes' sines, and of the axes it changes
// when lines leave a choice. A tilt is solved only from two lines of its kind lying apart (a tenth
// of the half diagonal), as two close together can't tell it from wobble. solved, when given, is set
// to the axes it solved. Nothing to solve or no line gives start.
PhotoWarp solveGuides(const QList<GuideLine> &lines, QSizeF canvas, PhotoWarp start, WarpAxes axes,
                      WarpAxes *solved = nullptr);
