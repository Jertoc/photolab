#include "perspective.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

double slopeError(const QList<GuideLine> &lines, QSizeF canvas, PhotoWarp warp) {
    double sum = 0;
    for (const auto &line : lines) {
        const QPointF from = warpPoint(line.from, canvas, warp), to = warpPoint(line.to, canvas, warp);
        // A line through the horizon of a strong tilt is no answer.
        if (!unwarpPoint(from, canvas, warp) || !unwarpPoint(to, canvas, warp) || !std::isfinite(from.x()) ||
            !std::isfinite(to.x()))
            return std::numeric_limits<double>::infinity();
        const double dx = to.x() - from.x(), dy = to.y() - from.y(), length = dx * dx + dy * dy;
        if (length <= 0)
            continue;
        sum += (line.upright ? dx * dx : dy * dy) / length;
    }
    return sum;
}

}  // namespace

PhotoWarp solveGuides(const QList<GuideLine> &lines, QSizeF canvas, PhotoWarp start, WarpAxes axes) {
    if (lines.isEmpty() || canvas.isEmpty() || !(axes.straighten || axes.vertical || axes.horizontal))
        return start;
    const int maxS = Adjustments::MaxStraighten, maxP = Adjustments::MaxPerspective;
    const auto cost = [&](PhotoWarp warp) {
        // A tie, as when two upright lines leave the horizontal tilt free, goes to the least change.
        const double ds = (warp.straighten - start.straighten) / double(maxS),
                     dv = (warp.vertical - start.vertical) / double(maxP),
                     dh = (warp.horizontal - start.horizontal) / double(maxP);
        return slopeError(lines, canvas, warp) + 1e-9 * (ds * ds + dv * dv + dh * dh);
    };
    const auto values = [](bool solved, int center, int reach, int step, int limit, int fixed) {
        QList<int> list;
        if (!solved) {
            list << fixed;
            return list;
        }
        for (int value = std::max(-limit, center - reach); value <= std::min(limit, center + reach); value += step)
            list << value;
        return list;
    };
    PhotoWarp best = start;
    double bestCost = cost(start);
    const auto search = [&](PhotoWarp center, int reachS, int stepS, int reachP, int stepP) {
        for (const int s : values(axes.straighten, center.straighten, reachS, stepS, maxS, start.straighten))
            for (const int v : values(axes.vertical, center.vertical, reachP, stepP, maxP, start.vertical))
                for (const int h : values(axes.horizontal, center.horizontal, reachP, stepP, maxP, start.horizontal)) {
                    const PhotoWarp warp{s, v, h};
                    const double value = cost(warp);
                    if (value < bestCost) {
                        bestCost = value;
                        best = warp;
                    }
                }
    };
    // Coarse over every value, then finer about the best, then whole steps until none is better.
    search(PhotoWarp{0, 0, 0}, 2 * maxS, 15, 2 * maxP, 5);
    search(best, 15, 3, 5, 1);
    search(best, 3, 1, 1, 1);
    for (int round = 0; round < 1000; ++round) {
        const PhotoWarp before = best;
        search(best, 1, 1, 1, 1);
        if (best == before)
            break;
    }
    return best;
}
