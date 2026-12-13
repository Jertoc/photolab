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

// The longest line read: far more than any keyword, title, or row needs, so a file of one huge
// line is refused before it costs anything.
constexpr qsizetype maximumLine = 4096;

bool space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

// A line's first few whitespace-separated words, as views into it; count says how many there
// were, up to one past what is kept.
struct Words {
    static constexpr int kept = 4;
    QByteArrayView word[kept];
    int count = 0;
};

Words words(QByteArrayView line) {
    Words list;
    qsizetype i = 0;
    while (list.count <= Words::kept) {
        while (i < line.size() && space(line[i]))
            ++i;
        if (i == line.size())
            break;
        const qsizetype from = i;
        while (i < line.size() && !space(line[i]))
            ++i;
        if (list.count < Words::kept)
            list.word[list.count] = line.sliced(from, i - from);
        ++list.count;
    }
    return list;
}

bool number(QByteArrayView word, float *out) {
    bool ok = false;
    const double value = word.toDouble(&ok);
    if (!ok || !std::isfinite(value) || std::abs(value) > 1e6)
        return false;
    *out = float(value);
    return true;
}

bool triple(const Words &list, int from, std::array<float, 3> *out) {
    if (list.count != from + 3)
        return false;
    for (int c = 0; c < 3; ++c)
        if (!number(list.word[from + c], &(*out)[c]))
            return false;
    return true;
}

QByteArrayView trimmed(QByteArrayView text) {
    while (!text.isEmpty() && space(text.front()))
        text.slice(1);
    while (!text.isEmpty() && space(text.back()))
        text.chop(1);
    return text;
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
    QByteArrayView text(bytes);
    // A byte order mark, as Windows tools write.
    if (text.startsWith("\xEF\xBB\xBF"))
        text.slice(3);
    // Lines end with LF, CRLF, or a lone CR; each is read in place.
    for (qsizetype at = 0; at < text.size();) {
        qsizetype end = at;
        while (end < text.size() && text[end] != '\n' && text[end] != '\r')
            ++end;
        QByteArrayView line = trimmed(text.sliced(at, end - at));
        at = end + 1;
        // Comments, however long, are skipped unread.
        if (line.isEmpty() || line.front() == '#')
            continue;
        if (line.size() > maximumLine)
            return fail();
        const char first = line.front();
        const bool data = first == '-' || first == '+' || first == '.' || (first >= '0' && first <= '9');
        // A comment after a row or a keyword is set aside too; a title may hold a '#'.
        if (!line.startsWith("TITLE") && line.contains('#'))
            line = trimmed(line.first(line.indexOf('#')));
        const Words list = words(line);
        const QByteArrayView key = list.word[0];
        cube = cube || key == "TITLE" || key == "LUT_3D_SIZE" || key == "LUT_1D_SIZE" || key == "DOMAIN_MIN" ||
               key == "DOMAIN_MAX" || key == "LUT_3D_INPUT_RANGE";
        if (data) {
            std::array<float, 3> rgb{};
            if (!sized || lut.values.size() >= expected * 3 || !triple(list, 0, &rgb))
                return fail();
            lut.values << rgb[0] << rgb[1] << rgb[2];
        } else if (!lut.values.isEmpty()) {
            // Keywords come before the table.
            return fail();
        } else if (key == "TITLE") {
            // Quoted, as the specification asks; some tools leave the quotes off, and their title is
            // the rest of the line.
            const qsizetype open = line.indexOf('"'), close = line.lastIndexOf('"');
            QByteArrayView title = open >= 0 && close > open ? line.sliced(open + 1, close - open - 1)
                                                              : trimmed(line.sliced(key.size()));
            // A quote left open is dropped.
            if (!(open >= 0 && close > open) && title.startsWith('"'))
                title.slice(1);
            lut.title = QString::fromUtf8(title).simplified();
            // Not splitting a character in two.
            if (lut.title.size() > 200)
                lut.title.truncate(lut.title.at(199).isHighSurrogate() ? 199 : 200);
        } else if (key == "LUT_1D_SIZE") {
            return {CubeStatus::Unsupported, {}};
        } else if (key == "LUT_3D_SIZE") {
            float size = 0;
            if (sized || list.count != 2 || !number(list.word[1], &size) || size != std::floor(size) || size < 2)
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
            if (list.count != 3 || !number(list.word[1], &low) || !number(list.word[2], &high))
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
        // NaN counts as the low edge; infinities hold to their own.
        float v = std::isnan(rgb[c]) ? 0.f : (rgb[c] - lut.domainMin[c]) / span;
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

bool applyLook(QImage &image, const CubeLut &lut, int amount) {
    const QImage::Format format = image.format();
    const bool eight = format == QImage::Format_RGB32 || format == QImage::Format_ARGB32;
    const bool sixteen = format == QImage::Format_RGBX64 || format == QImage::Format_RGBA64;
    if (!eight && !sixteen)
        return false;
    if (lut.size < 2 || lut.values.size() != qsizetype(lut.size) * lut.size * lut.size * 3 || amount <= 0)
        return true;
    const float mixAmount = std::min(amount, 100) / 100.f;
    const auto blend = [&](float original, float looked) {
        return original + (std::clamp(looked, 0.f, 1.f) - original) * mixAmount;
    };
    // The address is taken once, here: scanLine may detach, which isn't safe from several threads.
    uchar *const bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    if (eight) {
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
    } else {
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
    return true;
}
