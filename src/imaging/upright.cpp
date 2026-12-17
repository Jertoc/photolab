#include "upright.h"

#include "lens.h"

#include <QPainter>
#include <QTransform>
#include <algorithm>
#include <cmath>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace upright {

namespace {
// The long edge lines are found at: enough for a building's edges, quick to search, and the same
// for a preview and a larger original.
constexpr int detectionEdge = 1024;
// Lines further than this from upright or level are neither (a roof's slope, a diagonal).
constexpr double maximumLean = 30;
// The most lines of each kind the solve weighs: the longest decide it.
constexpr int linesPerKind = 32;
}  // namespace

QImage measuredPhoto(const QImage &original, const Adjustments &edits) {
    if (original.isNull())
        return {};
    QImage corrected = original.convertToFormat(QImage::Format_ARGB32);
    lens::apply(corrected, edits);
    if (edits.rotation)
        corrected = corrected.transformed(QTransform().rotate(edits.rotation * 90));
    Qt::Orientations flips;
    if (edits.flipHorizontal)
        flips |= Qt::Horizontal;
    if (edits.flipVertical)
        flips |= Qt::Vertical;
    return flips ? corrected.flipped(flips) : corrected;
}

QList<GuideLine> findLines(const QImage &photo) {
    if (photo.isNull())
        return {};
    // Transparent pixels count as black, as an opaque export shows them.
    QImage opaque(photo.size(), QImage::Format_RGB888);
    opaque.fill(Qt::black);
    {
        QPainter painter(&opaque);
        painter.drawImage(0, 0, photo);
    }
    const cv::Mat full(opaque.height(), opaque.width(), CV_8UC3, const_cast<uchar *>(opaque.constBits()),
                       size_t(opaque.bytesPerLine()));
    const double scale = std::min(1.0, double(detectionEdge) / std::max(opaque.width(), opaque.height()));
    cv::Mat small;
    if (scale < 1)
        cv::resize(full, small,
                   cv::Size(std::max(1, int(std::lround(opaque.width() * scale))),
                            std::max(1, int(std::lround(opaque.height() * scale)))),
                   0, 0, cv::INTER_AREA);
    else
        small = full.clone();
    const double sx = double(opaque.width()) / small.cols, sy = double(opaque.height()) / small.rows;

    // The edges of each channel, so an edge between colors of one brightness (a beige wall against
    // a blue sky) counts. Each is smoothed first, and a noisy channel needs stronger edges: its
    // noise, measured as Immerkaer's fast estimate does (the mean response to a Laplacian
    // difference, which cancels smooth tones), raises the thresholds, so noise and fine texture
    // make no edges, and nor does a gentle gradient.
    std::vector<cv::Mat> channels;
    cv::split(small, channels);
    const cv::Matx33f laplacians(1, -2, 1, -2, 4, -2, 1, -2, 1);
    cv::Mat edges = cv::Mat::zeros(small.size(), CV_8UC1);
    for (const cv::Mat &channel : channels) {
        double noise = 0;
        if (channel.cols > 2 && channel.rows > 2) {
            cv::Mat response;
            cv::filter2D(channel, response, CV_32F, laplacians);
            const cv::Rect inner(1, 1, channel.cols - 2, channel.rows - 2);
            noise = std::sqrt(M_PI / 2) / 6 * cv::mean(cv::abs(response(inner)))[0];
        }
        const double high = std::max(90.0, 12 * noise);
        cv::Mat blurred, found;
        cv::GaussianBlur(channel, blurred, cv::Size(5, 5), 1.2);
        cv::Canny(blurred, found, high / 3, high, 3, true);
        edges |= found;
    }
    const int longEdge = std::max(small.cols, small.rows);
    const double minimumLength = std::max(16.0, 0.06 * longEdge);
    // Thickened a pixel each way, so the transform's walk along a line that leans a little doesn't
    // step off it where its pixels step across.
    cv::Mat thick;
    cv::dilate(edges, thick, cv::Mat());
    std::vector<cv::Vec4i> segments;
    cv::HoughLinesP(thick, segments, 1, CV_PI / 1800, int(minimumLength / 2), minimumLength,
                    std::max(2.0, 0.004 * longEdge));

    struct Found {
        GuideLine line;
        double length;
    };
    std::vector<Found> upright, level;
    const double lean = std::tan(maximumLean * M_PI / 180);
    for (const auto &s : segments) {
        // The walk's ends lie anywhere across the thickened edge, so the line is fitted again, by
        // least squares, to the edge's own pixels within two pixels of it, between its ends.
        const cv::Point2d a(s[0], s[1]), b(s[2], s[3]);
        const double span = cv::norm(b - a);
        if (span <= 0)
            continue;
        const cv::Point2d along = (b - a) / span, across(-along.y, along.x);
        std::vector<cv::Point2f> points;
        for (int t = 0; t <= int(span); ++t)
            for (int o = -2; o <= 2; ++o) {
                const cv::Point2d p = a + along * double(t) + across * double(o);
                const int x = int(std::lround(p.x)), y = int(std::lround(p.y));
                if (x >= 0 && y >= 0 && x < edges.cols && y < edges.rows && edges.at<uchar>(y, x))
                    points.emplace_back(float(x), float(y));
            }
        std::sort(points.begin(), points.end(), [](const cv::Point2f &p, const cv::Point2f &q) {
            return p.y < q.y || (p.y == q.y && p.x < q.x);
        });
        points.erase(std::unique(points.begin(), points.end()), points.end());
        cv::Point2d from = a, to = b;
        if (points.size() >= size_t(minimumLength / 2)) {
            // The orthogonal least-squares line: through the points' centroid, along the principal
            // axis of their covariance.
            cv::Point2d origin(0, 0);
            for (const auto &p : points)
                origin += cv::Point2d(p.x, p.y);
            origin *= 1.0 / double(points.size());
            double xx = 0, xy = 0, yy = 0;
            for (const auto &p : points) {
                const double x = p.x - origin.x, y = p.y - origin.y;
                xx += x * x;
                xy += x * y;
                yy += y * y;
            }
            const double angle = 0.5 * std::atan2(2 * xy, xx - yy);
            const cv::Point2d direction(std::cos(angle), std::sin(angle));
            from = origin + direction * (a - origin).dot(direction);
            to = origin + direction * (b - origin).dot(direction);
        }
        // In the photo's pixels, at the centers of the copy's.
        GuideLine line{QPointF((from.x + 0.5) * sx, (from.y + 0.5) * sy), QPointF((to.x + 0.5) * sx, (to.y + 0.5) * sy)};
        const double dx = std::abs(line.to.x() - line.from.x()), dy = std::abs(line.to.y() - line.from.y());
        const double length = std::hypot(dx, dy);
        if (dx <= lean * dy) {
            line.upright = true;
            upright.push_back({line, length});
        } else if (dy <= lean * dx) {
            line.upright = false;
            level.push_back({line, length});
        }
    }
    // Longest first; the transform's own order (which is fixed) settles a tie.
    const auto longest = [](const Found &a, const Found &b) { return a.length > b.length; };
    std::stable_sort(upright.begin(), upright.end(), longest);
    std::stable_sort(level.begin(), level.end(), longest);
    upright.resize(std::min<size_t>(upright.size(), linesPerKind));
    level.resize(std::min<size_t>(level.size(), linesPerKind));
    const double top = std::max(upright.empty() ? 0 : upright.front().length, level.empty() ? 0 : level.front().length);
    QList<GuideLine> lines;
    for (const auto *kind : {&upright, &level})
        for (const auto &found : *kind) {
            GuideLine line = found.line;
            line.weight = found.length / top;
            lines << line;
        }
    return lines;
}

std::optional<PhotoWarp> solve(const QImage &photo, Mode mode) {
    const QList<GuideLine> lines = findLines(photo);
    const QSizeF canvas(photo.size());
    QList<GuideLine> level;
    for (const auto &line : lines)
        if (!line.upright)
            level << line;
    WarpAxes able;
    switch (mode) {
    case Mode::Level: {
        if (level.isEmpty())
            return std::nullopt;
        return solveGuides(level, canvas, {}, {true, false, false});
    }
    case Mode::Vertical: {
        const PhotoWarp warp = solveGuides(lines, canvas, {}, {true, true, false}, &able);
        if (!able.vertical)
            return std::nullopt;
        return warp;
    }
    case Mode::Full: {
        const PhotoWarp warp = solveGuides(lines, canvas, {}, {true, true, true}, &able);
        if (!able.vertical || !able.horizontal)
            return std::nullopt;
        return warp;
    }
    case Mode::Auto: {
        if (lines.isEmpty())
            return std::nullopt;
        PhotoWarp warp = solveGuides(lines, canvas, {}, {true, true, true}, &able);
        // A tilt beyond the limit stops at it, and the rest is solved again around it.
        const auto limited = [](int tilt) { return std::clamp(tilt, -autoPerspectiveLimit, autoPerspectiveLimit); };
        if (limited(warp.vertical) != warp.vertical || limited(warp.horizontal) != warp.horizontal) {
            const PhotoWarp start(0, limited(warp.vertical), limited(warp.horizontal));
            const WarpAxes axes{true, able.vertical && start.vertical == warp.vertical,
                                able.horizontal && start.horizontal == warp.horizontal};
            warp = solveGuides(lines, canvas, start, axes);
            // The tilt solved again may itself go beyond.
            warp.vertical = limited(warp.vertical);
            warp.horizontal = limited(warp.horizontal);
        }
        return warp;
    }
    }
    return std::nullopt;
}

}  // namespace upright
