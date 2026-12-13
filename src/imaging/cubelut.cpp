#include "cubelut.h"

#include <QList>
#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <thread>
#include <vector>

namespace {

// The line's whitespace-separated words.
QList<QByteArray> words(const QByteArray &line) {
    QList<QByteArray> list;
    for (const QByteArray &word : line.simplified().split(' '))
        if (!word.isEmpty())
            list << word;
    return list;
}

bool number(const QByteArray &word, float *out) {
    bool ok = false;
    const double value = word.toDouble(&ok);
    if (!ok || !std::isfinite(value) || std::abs(value) > 1e6)
        return false;
    *out = float(value);
    return true;
}

bool triple(const QList<QByteArray> &list, qsizetype from, std::array<float, 3> *out) {
    if (list.size() != from + 3)
        return false;
    for (int c = 0; c < 3; ++c)
        if (!number(list[from + c], &(*out)[c]))
            return false;
    return true;
}

// Runs rows(first, last) over bands of 32 rows of height on as many threads as are free: the cores,
// divided among the global pool's busy workers when called from one. A thread that can't start
// leaves its bands to the others.
void inBands(int height, const std::function<void(int, int)> &rows) {
    constexpr int band = 32;
    const int bands = (height + band - 1) / band;
    QThreadPool *pool = QThreadPool::globalInstance();
    const int busy = pool->contains(QThread::currentThread()) ? std::max(1, pool->activeThreadCount()) : 1;
    const int threads = std::clamp(QThread::idealThreadCount() / busy, 1, std::max(1, bands));
    std::atomic<int> next{0};
    const auto work = [&] {
        for (int b = next++; b < bands; b = next++)
            rows(b * band, std::min(height, (b + 1) * band));
    };
    std::vector<std::thread> workers;
    try {
        for (int t = 1; t < threads; ++t)
            workers.emplace_back(work);
    } catch (...) {
    }
    work();
    for (auto &worker : workers)
        worker.join();
}

}  // namespace

CubeRead readCube(const QByteArray &bytes) {
    CubeRead result;
    if (bytes.size() > maximumCubeBytes)
        return result;
    CubeLut lut;
    bool sized = false;
    // A failure before a .cube keyword names it one isn't a .cube file.
    bool cube = false;
    const auto fail = [&] { return CubeRead{cube ? CubeStatus::Malformed : CubeStatus::NotCube, {}}; };
    qsizetype expected = 0;
    for (QByteArray line : bytes.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        const QList<QByteArray> list = words(line);
        const QByteArray &key = list.first();
        cube = cube || key == "TITLE" || key == "LUT_3D_SIZE" || key == "LUT_1D_SIZE" || key == "DOMAIN_MIN" ||
               key == "DOMAIN_MAX" || key == "LUT_3D_INPUT_RANGE";
        const bool data = key.front() == '-' || key.front() == '+' || key.front() == '.' ||
                          (key.front() >= '0' && key.front() <= '9');
        if (data) {
            std::array<float, 3> rgb{};
            if (!sized || lut.values.size() >= expected * 3 || !triple(list, 0, &rgb))
                return fail();
            lut.values << rgb[0] << rgb[1] << rgb[2];
        } else if (!lut.values.isEmpty()) {
            // Keywords come before the table.
            return fail();
        } else if (key == "TITLE") {
            const qsizetype open = line.indexOf('"'), close = line.lastIndexOf('"');
            if (open < 0 || close <= open)
                return fail();
            lut.title = QString::fromUtf8(line.mid(open + 1, close - open - 1)).simplified().left(200);
        } else if (key == "LUT_1D_SIZE") {
            return {CubeStatus::Unsupported, {}};
        } else if (key == "LUT_3D_SIZE") {
            float size = 0;
            if (sized || list.size() != 2 || !number(list[1], &size) || size != std::floor(size) || size < 2)
                return fail();
            if (size > maximumCubeSize)
                return {CubeStatus::Unsupported, {}};
            sized = true;
            lut.size = int(size);
            expected = qsizetype(lut.size) * lut.size * lut.size;
            lut.values.reserve(expected * 3);
        } else if (key == "DOMAIN_MIN") {
            if (!triple(list, 1, &lut.domainMin))
                return fail();
        } else if (key == "DOMAIN_MAX") {
            if (!triple(list, 1, &lut.domainMax))
                return fail();
        } else if (key == "LUT_3D_INPUT_RANGE") {
            float low = 0, high = 0;
            if (list.size() != 3 || !number(list[1], &low) || !number(list[2], &high))
                return fail();
            lut.domainMin = {low, low, low};
            lut.domainMax = {high, high, high};
        } else {
            // Unknown keywords (LUT_1D_INPUT_RANGE and others' extensions) are allowed, as the
            // specification asks, but nothing else before the size names it a .cube file.
            const bool keyword = std::all_of(key.cbegin(), key.cend(), [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            });
            if (!keyword)
                return fail();
        }
    }
    if (!sized || lut.values.size() != expected * 3)
        return fail();
    for (int c = 0; c < 3; ++c)
        if (!(lut.domainMax[c] > lut.domainMin[c]))
            return fail();
    result.status = CubeStatus::Read;
    result.lut = std::move(lut);
    return result;
}

std::array<float, 3> sampleCube(const CubeLut &lut, std::array<float, 3> rgb) {
    const int n = lut.size;
    float f[3];
    int i[3];
    for (int c = 0; c < 3; ++c) {
        const float span = lut.domainMax[c] - lut.domainMin[c];
        float v = std::isfinite(rgb[c]) ? (rgb[c] - lut.domainMin[c]) / span : 0.f;
        v = std::clamp(v, 0.f, 1.f) * float(n - 1);
        i[c] = std::min(int(v), n - 2);
        f[c] = v - float(i[c]);
    }
    const float *values = lut.values.constData();
    const auto at = [&](int dr, int dg, int db) {
        return values + ((qsizetype(i[2] + db) * n + (i[1] + dg)) * n + (i[0] + dr)) * 3;
    };
    const float *c000 = at(0, 0, 0), *c111 = at(1, 1, 1);
    const float fr = f[0], fg = f[1], fb = f[2];
    std::array<float, 3> out{};
    // Tetrahedral interpolation: the cube is split into six tetrahedra along its diagonal, and the
    // one holding the point is interpolated, from c000 through a and b to c111, which keeps neutral
    // inputs on the table's gray axis.
    const float *a, *b;
    float w1, w2, w3;
    if (fr > fg) {
        if (fg > fb) {
            a = at(1, 0, 0), b = at(1, 1, 0), w1 = fr, w2 = fg, w3 = fb;
        } else if (fr > fb) {
            a = at(1, 0, 0), b = at(1, 0, 1), w1 = fr, w2 = fb, w3 = fg;
        } else {
            a = at(0, 0, 1), b = at(1, 0, 1), w1 = fb, w2 = fr, w3 = fg;
        }
    } else {
        if (fb > fg) {
            a = at(0, 0, 1), b = at(0, 1, 1), w1 = fb, w2 = fg, w3 = fr;
        } else if (fb > fr) {
            a = at(0, 1, 0), b = at(0, 1, 1), w1 = fg, w2 = fb, w3 = fr;
        } else {
            a = at(0, 1, 0), b = at(1, 1, 0), w1 = fg, w2 = fr, w3 = fb;
        }
    }
    for (int c = 0; c < 3; ++c)
        out[c] = c000[c] + w1 * (a[c] - c000[c]) + w2 * (b[c] - a[c]) + w3 * (c111[c] - b[c]);
    return out;
}

void applyLook(QImage &image, const CubeLut &lut, int amount) {
    if (lut.size < 2 || lut.values.size() != qsizetype(lut.size) * lut.size * lut.size * 3 || amount <= 0)
        return;
    const float mixAmount = std::min(amount, 100) / 100.f;
    const auto blend = [&](float original, float looked) {
        return original + (std::clamp(looked, 0.f, 1.f) - original) * mixAmount;
    };
    const QImage::Format format = image.format();
    // The address is taken once, here: scanLine may detach, which isn't safe from several threads.
    uchar *const bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    if (format == QImage::Format_RGB32 || format == QImage::Format_ARGB32) {
        inBands(image.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *row = reinterpret_cast<QRgb *>(bits + y * stride);
            for (int x = 0; x < image.width(); ++x) {
                const QRgb p = row[x];
                const std::array<float, 3> in{qRed(p) / 255.f, qGreen(p) / 255.f, qBlue(p) / 255.f};
                const auto out = sampleCube(lut, in);
                row[x] = qRgba(int(std::lround(blend(in[0], out[0]) * 255)), int(std::lround(blend(in[1], out[1]) * 255)),
                               int(std::lround(blend(in[2], out[2]) * 255)), qAlpha(p));
            }
        }
        });
    } else if (format == QImage::Format_RGBX64 || format == QImage::Format_RGBA64) {
        inBands(image.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(bits + y * stride);
            for (int x = 0; x < image.width(); ++x) {
                QRgba64 &p = row[x];
                const std::array<float, 3> in{p.red() / 65535.f, p.green() / 65535.f, p.blue() / 65535.f};
                const auto out = sampleCube(lut, in);
                p.setRed(quint16(std::lround(blend(in[0], out[0]) * 65535)));
                p.setGreen(quint16(std::lround(blend(in[1], out[1]) * 65535)));
                p.setBlue(quint16(std::lround(blend(in[2], out[2]) * 65535)));
            }
        }
        });
    }
}
