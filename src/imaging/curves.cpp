#include "curves.h"

#include <QStringList>
#include <algorithm>
#include <cmath>

bool curveIsValid(const std::vector<QPoint> &points) {
    if (points.empty())
        return true;
    if (points.size() < 2 || points.size() > std::size_t(maximumCurvePoints))
        return false;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const QPoint p = points[i];
        if (p.x() < 0 || p.x() > 255 || p.y() < 0 || p.y() > 255)
            return false;
        if (i && p.x() <= points[i - 1].x())
            return false;
    }
    return true;
}

bool curveIsIdentity(const std::vector<QPoint> &points) {
    return std::all_of(points.begin(), points.end(), [](QPoint p) { return p.x() == p.y(); }) &&
           (points.empty() || (points.front() == QPoint(0, 0) && points.back() == QPoint(255, 255)));
}

std::vector<QPoint> normalizedCurve(const std::vector<QPoint> &points) {
    return curveIsIdentity(points) ? std::vector<QPoint>{} : points;
}

namespace {
// Fritsch-Carlson tangents: monotone between any two points whose y are in order.
std::vector<double> tangents(const std::vector<QPoint> &points) {
    const std::size_t n = points.size();
    std::vector<double> slope(n - 1), m(n);
    for (std::size_t i = 0; i + 1 < n; ++i)
        slope[i] = double(points[i + 1].y() - points[i].y()) / (points[i + 1].x() - points[i].x());
    m[0] = slope[0];
    m[n - 1] = slope[n - 2];
    for (std::size_t i = 1; i + 1 < n; ++i)
        m[i] = slope[i - 1] * slope[i] <= 0 ? 0 : (slope[i - 1] + slope[i]) / 2;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (slope[i] == 0) {
            m[i] = m[i + 1] = 0;
            continue;
        }
        const double a = m[i] / slope[i], b = m[i + 1] / slope[i];
        const double length = a * a + b * b;
        if (length > 9) {
            const double t = 3 / std::sqrt(length);
            m[i] = t * a * slope[i];
            m[i + 1] = t * b * slope[i];
        }
    }
    return m;
}

double evaluate(const std::vector<QPoint> &points, const std::vector<double> &m, double x) {
    // x in 0..255.
    if (x <= points.front().x())
        return points.front().y();
    if (x >= points.back().x())
        return points.back().y();
    const auto upper = std::upper_bound(points.begin(), points.end(), x, [](double v, QPoint p) { return v < p.x(); });
    const std::size_t i = std::size_t(upper - points.begin()) - 1;
    const double h = points[i + 1].x() - points[i].x();
    const double t = (x - points[i].x()) / h;
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * points[i].y() + (t3 - 2 * t2 + t) * h * m[i] +
           (-2 * t3 + 3 * t2) * points[i + 1].y() + (t3 - t2) * h * m[i + 1];
}
} // namespace

ToneCurve::ToneCurve(const std::vector<QPoint> &points) {
    if (curveIsIdentity(points) || !curveIsValid(points))
        return;
    m_points = points;
    m_tangents = tangents(points);
}

double ToneCurve::operator()(double x) const {
    if (m_points.empty())
        return x;
    return std::clamp(evaluate(m_points, m_tangents, std::clamp(x, 0.0, 1.0) * 255) / 255, 0.0, 1.0);
}

double evaluateCurve(const std::vector<QPoint> &points, double x) {
    return ToneCurve(points)(x);
}

std::vector<double> curveTable(const std::vector<QPoint> &points, int size) {
    std::vector<double> table(std::size_t(std::max(size, 2)));
    const double last = double(table.size() - 1);
    const ToneCurve curve(points);
    for (std::size_t i = 0; i < table.size(); ++i)
        table[i] = curve(i / last);
    return table;
}

QString formatCurve(const std::vector<QPoint> &points) {
    QStringList parts;
    for (const QPoint p : points)
        parts << QString("%1:%2").arg(p.x()).arg(p.y());
    return parts.join(',');
}

std::optional<std::vector<QPoint>> parseCurve(const QString &text) {
    std::vector<QPoint> points;
    for (const QString &part : text.split(',')) {
        const QStringList xy = part.trimmed().split(':');
        bool okX = false, okY = false;
        const int x = xy.size() == 2 ? xy[0].trimmed().toInt(&okX) : 0;
        const int y = xy.size() == 2 ? xy[1].trimmed().toInt(&okY) : 0;
        if (!okX || !okY)
            return std::nullopt;
        points.push_back(QPoint(x, y));
    }
    if (points.empty() || !curveIsValid(points))
        return std::nullopt;
    return points;
}
