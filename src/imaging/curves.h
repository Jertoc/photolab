#pragma once

#include "adjustments.h"

#include <QString>
#include <optional>
#include <vector>

// Point curves (issue #13, second slice). A curve is 2 to 16 points in display values 0..255, x
// strictly increasing; an empty curve is the identity. Between points it is a monotone cubic
// (Fritsch-Carlson), so it never overshoots a pair of points, and outside the first and last x it is
// flat at their y.

inline constexpr int maximumCurvePoints = 16;

// The recipe and XMP key, and the CLI flag, for each curve, in Adjustments::Curve order.
inline constexpr std::array<const char *, Adjustments::CurveCount> curveKeys{"rgb", "red", "green", "blue"};
inline constexpr std::array<const char *, Adjustments::CurveCount> curveFlags{"--curve-rgb", "--curve-red",
                                                                              "--curve-green", "--curve-blue"};

bool curveIsValid(const std::vector<QPoint> &points);
// The identity is a straight line from (0, 0) to (255, 255) through any points on it, too.
bool curveIsIdentity(const std::vector<QPoint> &points);
// The curve, with an identity curve as the empty list it means.
std::vector<QPoint> normalizedCurve(const std::vector<QPoint> &points);
// The curve at x, in 0..1, as 0..1. The identity returns x exactly.
double evaluateCurve(const std::vector<QPoint> &points, double x);
// A table of the curve at size evenly spaced inputs from 0 to 1.
std::vector<double> curveTable(const std::vector<QPoint> &points, int size);

// The curve with its tangents worked out once, for evaluating many values: exactly evaluateCurve.
class ToneCurve {
public:
    explicit ToneCurve(const std::vector<QPoint> &points);
    bool identity() const { return m_points.empty(); }
    double operator()(double x) const;

private:
    std::vector<QPoint> m_points;  // Empty for the identity.
    std::vector<double> m_tangents;
};

// "X:Y,X:Y,..." for the CLI and XMP; parsing returns nothing for text that isn't a valid curve.
QString formatCurve(const std::vector<QPoint> &points);
std::optional<std::vector<QPoint>> parseCurve(const QString &text);
