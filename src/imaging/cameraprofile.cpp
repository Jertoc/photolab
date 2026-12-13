#include "cameraprofile.h"

#include <QFile>
#include <QHash>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace {

// DNG tags a DCP uses.
enum DcpTag : quint16 {
    UniqueCameraModel = 50708,
    ColorMatrix1 = 50721,
    ColorMatrix2 = 50722,
    CalibrationIlluminant1 = 50778,
    CalibrationIlluminant2 = 50779,
    ProfileName = 50936,
    ProfileHueSatMapDims = 50937,
    ProfileHueSatMapData1 = 50938,
    ProfileHueSatMapData2 = 50939,
    ProfileToneCurve = 50940,
    ProfileCopyright = 50942,
    ForwardMatrix1 = 50964,
    ForwardMatrix2 = 50965,
    ProfileLookTableDims = 50981,
    ProfileLookTableData = 50982,
    ProfileHueSatMapEncoding = 51107,
    ProfileLookTableEncoding = 51108,
    BaselineExposureOffset = 51109,
    CalibrationIlluminant3 = 52529,
};

// LightSource "other", whose white is given as IlluminantData (DNG 1.6).
constexpr int otherIlluminant = 255;

// The largest table dimension and the most entries in a hue, saturation, and value table. Adobe's
// own are at most 90 x 30 x 1 and 36 x 8 x 16.
constexpr int maximumTableDivisions = 256;
constexpr qint64 maximumTableEntries = 1 << 20;
constexpr int maximumToneCurvePoints = 4096;

enum class Failure { None, Malformed, Unsupported };

class Ifd {
public:
    struct Entry {
        quint16 type = 0;
        quint32 count = 0;
        qint64 offset = 0;  // Of the value in the file
    };

    explicit Ifd(const QByteArray &bytes) : m_bytes(bytes) {}

    // Reads the first directory; false when the header or the directory is out of bounds.
    bool read() {
        if (m_bytes.size() < 8)
            return false;
        if (m_bytes.startsWith("IIRC"))
            m_littleEndian = true;
        else if (m_bytes.startsWith("MMCR"))
            m_littleEndian = false;
        else
            return false;
        const qint64 start = u32(4);
        if (start < 8 || start + 2 > m_bytes.size())
            return false;
        const int count = u16(start);
        if (start + 2 + qint64(count) * 12 > m_bytes.size())
            return false;
        for (int i = 0; i < count; ++i) {
            const qint64 at = start + 2 + qint64(i) * 12;
            Entry entry;
            const quint16 tag = u16(at);
            entry.type = u16(at + 2);
            entry.count = u32(at + 4);
            const int size = typeSize(entry.type);
            if (size == 0)
                continue;  // A type Photo Lab never reads
            const qint64 length = qint64(entry.count) * size;
            entry.offset = length <= 4 ? at + 8 : qint64(u32(at + 8));
            if (entry.offset + length > m_bytes.size())
                return false;
            if (!m_entries.contains(tag))
                m_entries.insert(tag, entry);
        }
        return true;
    }

    bool has(quint16 tag) const { return m_entries.contains(tag); }
    quint32 count(quint16 tag) const { return m_entries.value(tag).count; }

    // Every value of a numeric tag; nothing for a tag that isn't numeric, more than maximum values,
    // a zero denominator, or a value that isn't finite. The count is checked before anything is
    // allocated.
    std::optional<std::vector<double>> numbers(quint16 tag, quint32 maximum) const {
        const Entry entry = m_entries.value(tag);
        if (entry.count > maximum)
            return std::nullopt;
        std::vector<double> values;
        values.reserve(entry.count);
        for (quint32 i = 0; i < entry.count; ++i) {
            const qint64 at = entry.offset + qint64(i) * typeSize(entry.type);
            double value = 0;
            switch (entry.type) {
            case 1: value = at < m_bytes.size() ? quint8(m_bytes.at(at)) : 0; break;
            case 3: value = u16(at); break;
            case 4: value = u32(at); break;
            case 8: value = qint16(u16(at)); break;
            case 9: value = qint32(u32(at)); break;
            case 5:
            case 10: {
                const quint32 numerator = u32(at);
                const quint32 denominator = u32(at + 4);
                if (denominator == 0)
                    return std::nullopt;
                value = entry.type == 5 ? double(numerator) / denominator
                                        : double(qint32(numerator)) / qint32(denominator);
                break;
            }
            case 11: {
                const quint32 bits = u32(at);
                float f;
                std::memcpy(&f, &bits, sizeof f);
                value = f;
                break;
            }
            case 12: {
                const quint64 bits = (m_littleEndian ? quint64(u32(at)) | quint64(u32(at + 4)) << 32
                                                     : quint64(u32(at)) << 32 | quint64(u32(at + 4)));
                std::memcpy(&value, &bits, sizeof value);
                break;
            }
            default: return std::nullopt;
            }
            if (!std::isfinite(value))
                return std::nullopt;
            values.push_back(value);
        }
        return values;
    }

    // An ASCII or BYTE tag as UTF-8, up to its first NUL.
    QString text(quint16 tag) const {
        const Entry entry = m_entries.value(tag);
        if (entry.type != 1 && entry.type != 2 && entry.type != 7)
            return {};
        QByteArray value = m_bytes.mid(entry.offset, entry.count);
        const qsizetype nul = value.indexOf('\0');
        if (nul >= 0)
            value.truncate(nul);
        return QString::fromUtf8(value).trimmed();
    }

private:
    static int typeSize(quint16 type) {
        switch (type) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: return 4;
        case 5: case 10: case 12: return 8;
        default: return 0;
        }
    }
    // Every read is checked against the file's end; past it reads 0 (read() rules that out first).
    quint16 u16(qint64 at) const {
        uchar data[2]{};
        if (at >= 0 && at + 2 <= m_bytes.size())
            std::memcpy(data, m_bytes.constData() + at, 2);
        return m_littleEndian ? qFromLittleEndian<quint16>(data) : qFromBigEndian<quint16>(data);
    }
    quint32 u32(qint64 at) const {
        uchar data[4]{};
        if (at >= 0 && at + 4 <= m_bytes.size())
            std::memcpy(data, m_bytes.constData() + at, 4);
        return m_littleEndian ? qFromLittleEndian<quint32>(data) : qFromBigEndian<quint32>(data);
    }

    const QByteArray &m_bytes;
    bool m_littleEndian = true;
    QHash<quint16, Entry> m_entries;
};

// A 3 x 3 matrix tag. Twelve values are a four-color camera's.
Failure readMatrix(const Ifd &ifd, quint16 tag, std::optional<Matrix3> &out) {
    if (!ifd.has(tag))
        return Failure::None;
    if (ifd.count(tag) == 12)
        return Failure::Unsupported;
    const auto values = ifd.numbers(tag, 9);
    if (!values || values->size() != 9)
        return Failure::Malformed;
    Matrix3 matrix{};
    for (int i = 0; i < 9; ++i) {
        if (std::abs((*values)[i]) > 1e4)
            return Failure::Malformed;
        matrix[i] = (*values)[i];
    }
    if (!inverted(matrix))
        return Failure::Malformed;
    out = matrix;
    return Failure::None;
}

bool readEncoding(const Ifd &ifd, quint16 tag, bool &srgb) {
    if (!ifd.has(tag))
        return true;
    const auto values = ifd.numbers(tag, 1);
    if (!values || values->size() != 1 || ((*values)[0] != 0 && (*values)[0] != 1))
        return false;
    srgb = (*values)[0] == 1;
    return true;
}

// A hue, saturation, and value table with its dimensions; an absent table is empty.
bool readTable(const Ifd &ifd, quint16 dimsTag, quint16 dataTag, quint16 encodingTag, HueSatMap &map) {
    if (!ifd.has(dataTag))
        return true;
    const auto dims = ifd.numbers(dimsTag, 3);
    if (!dims || dims->size() != 3)
        return false;
    const double hues = (*dims)[0], saturations = (*dims)[1], values = (*dims)[2];
    if (hues < 1 || saturations < 2 || values < 0 || hues > maximumTableDivisions
        || saturations > maximumTableDivisions || values > maximumTableDivisions)
        return false;
    map.hues = int(hues);
    map.saturations = int(saturations);
    map.values = std::max(1, int(values));
    const qint64 entries = qint64(map.hues) * map.saturations * map.values;
    if (entries > maximumTableEntries || ifd.count(dataTag) != entries * 3)
        return false;
    const auto data = ifd.numbers(dataTag, quint32(entries * 3));
    if (!data)
        return false;
    map.entries.reserve(data->size());
    for (size_t i = 0; i < data->size(); ++i) {
        const double value = (*data)[i];
        // A hue shift in degrees, then a saturation and a value scale that can't be negative.
        if ((i % 3 == 0 && std::abs(value) > 360) || (i % 3 != 0 && (value < 0 || value > 1e3)))
            return false;
        map.entries.append(float(value));
    }
    return readEncoding(ifd, encodingTag, map.srgbValues);
}

int readIlluminant(const Ifd &ifd, quint16 tag, bool &ok) {
    if (!ifd.has(tag))
        return 0;
    const auto values = ifd.numbers(tag, 1);
    if (!values || values->size() != 1 || (*values)[0] < 0 || (*values)[0] > 65535) {
        ok = false;
        return 0;
    }
    return int((*values)[0]);
}

ProfileRead readDcp(const QByteArray &bytes) {
    ProfileRead result;
    result.kind = ProfileKind::Dcp;
    Ifd ifd(bytes);
    if (!ifd.read()) {
        result.status = ProfileStatus::Malformed;
        return result;
    }
    auto fail = [&result](Failure failure) {
        result.status = failure == Failure::Unsupported ? ProfileStatus::Unsupported : ProfileStatus::Malformed;
        result.camera = {};
        return result;
    };
    CameraProfile &profile = result.camera;
    profile.name = ifd.text(ProfileName);
    profile.cameraModel = ifd.text(UniqueCameraModel);
    profile.copyright = ifd.text(ProfileCopyright);

    std::optional<Matrix3> colorMatrix1;
    if (!ifd.has(ColorMatrix1))
        return fail(Failure::Malformed);
    for (const auto &[tag, out] : {std::pair{quint16(ColorMatrix1), &colorMatrix1},
                                   std::pair{quint16(ColorMatrix2), &profile.colorMatrix2},
                                   std::pair{quint16(ForwardMatrix1), &profile.forwardMatrix1},
                                   std::pair{quint16(ForwardMatrix2), &profile.forwardMatrix2}}) {
        const Failure failure = readMatrix(ifd, tag, *out);
        if (failure != Failure::None)
            return fail(failure);
    }
    profile.colorMatrix1 = *colorMatrix1;

    bool ok = true;
    profile.illuminant1 = readIlluminant(ifd, CalibrationIlluminant1, ok);
    profile.illuminant2 = readIlluminant(ifd, CalibrationIlluminant2, ok);
    if (!ok)
        return fail(Failure::Malformed);
    // A third illuminant, or one given by its chromaticity (DNG 1.6), isn't read yet.
    if (ifd.has(CalibrationIlluminant3) || profile.illuminant1 == otherIlluminant
        || (profile.colorMatrix2 && profile.illuminant2 == otherIlluminant))
        return fail(Failure::Unsupported);
    if (!profile.colorMatrix2 || profile.illuminant2 == 0) {
        // One illuminant: anything for a second is ignored, as the DNG specification says.
        profile.colorMatrix2.reset();
        profile.forwardMatrix2.reset();
        profile.illuminant2 = 0;
    }

    if (!readTable(ifd, ProfileHueSatMapDims, ProfileHueSatMapData1, ProfileHueSatMapEncoding, profile.hueSatMap1)
        || !readTable(ifd, ProfileHueSatMapDims, ProfileHueSatMapData2, ProfileHueSatMapEncoding,
                      profile.hueSatMap2)
        || !readTable(ifd, ProfileLookTableDims, ProfileLookTableData, ProfileLookTableEncoding, profile.lookTable))
        return fail(Failure::Malformed);
    if (profile.hueSatMap1.isEmpty() || !profile.dualIlluminant())
        profile.hueSatMap2 = {};

    if (ifd.has(ProfileToneCurve)) {
        const auto values = ifd.numbers(ProfileToneCurve, maximumToneCurvePoints * 2);
        if (!values || values->size() % 2 != 0 || values->size() < 4
            || values->size() > size_t(maximumToneCurvePoints) * 2)
            return fail(Failure::Malformed);
        for (size_t i = 0; i < values->size(); i += 2) {
            const QPointF point((*values)[i], (*values)[i + 1]);
            if (point.x() < 0 || point.x() > 1 || point.y() < 0 || point.y() > 1
                || (!profile.toneCurve.isEmpty() && point.x() <= profile.toneCurve.last().x()))
                return fail(Failure::Malformed);
            profile.toneCurve.append(point);
        }
    }
    if (ifd.has(BaselineExposureOffset)) {
        const auto values = ifd.numbers(BaselineExposureOffset, 1);
        if (!values || values->size() != 1 || std::abs((*values)[0]) > 10)
            return fail(Failure::Malformed);
        profile.baselineExposureOffset = (*values)[0];
    }
    result.status = ProfileStatus::Read;
    return result;
}

Vec3 xyFromXyz(const Vec3 &xyz) {
    const double sum = xyz[0] + xyz[1] + xyz[2];
    return {xyz[0] / sum, xyz[1] / sum, 0};
}

Matrix3 blend(const Matrix3 &a, const Matrix3 &b, double weight) {
    Matrix3 result{};
    for (int i = 0; i < 9; ++i)
        result[i] = weight * a[i] + (1 - weight) * b[i];
    return result;
}

Matrix3 diagonal(const Vec3 &v) { return {v[0], 0, 0, 0, v[1], 0, 0, 0, v[2]}; }

double srgbEncode(double v) {
    return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}
double srgbDecode(double v) {
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

}  // namespace

Vec3 multiply(const Matrix3 &m, const Vec3 &v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
            m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

Matrix3 multiply(const Matrix3 &a, const Matrix3 &b) {
    Matrix3 result{};
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            for (int k = 0; k < 3; ++k)
                result[row * 3 + column] += a[row * 3 + k] * b[k * 3 + column];
    return result;
}

std::optional<Matrix3> inverted(const Matrix3 &m) {
    const Matrix3 cofactors{m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                            m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                            m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    const double determinant = m[0] * cofactors[0] + m[1] * cofactors[3] + m[2] * cofactors[6];
    double scale = 0;
    for (double value : m)
        scale = std::max(scale, std::abs(value));
    if (scale == 0 || std::abs(determinant) <= 1e-9 * scale * scale * scale)
        return std::nullopt;
    Matrix3 result{};
    for (int i = 0; i < 9; ++i)
        result[i] = cofactors[i] / determinant;
    return result;
}

ProfileRead readProfile(const QByteArray &bytes) {
    if (bytes.startsWith("IIRC") || bytes.startsWith("MMCR"))
        return readDcp(bytes);
    ProfileRead result;
    // An ICC profile's header has its signature at byte 36.
    if (bytes.size() < 128 || bytes.mid(36, 4) != "acsp") {
        result.status = ProfileStatus::NotProfile;
        return result;
    }
    result.kind = ProfileKind::Icc;
    const QColorSpace space = QColorSpace::fromIccProfile(bytes);
    if (!space.isValid())
        result.status = ProfileStatus::Malformed;
    else if (space.colorModel() != QColorSpace::ColorModel::Rgb)
        result.status = ProfileStatus::Unsupported;
    else {
        result.status = ProfileStatus::Read;
        result.icc = space;
    }
    return result;
}

ProfileRead readProfileFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    // Read with a limit rather than trust the size, which a pipe or /proc file doesn't report.
    const QByteArray bytes = file.read(maximumProfileBytes + 1);
    if (bytes.size() > maximumProfileBytes)
        return {};
    return readProfile(bytes);
}

double illuminantTemperature(int lightSource) {
    switch (lightSource) {
    case 17:  // Standard light A
    case 3:   // Tungsten
        return 2850;
    case 24:  // ISO studio tungsten
        return 3200;
    case 23:  // D50
        return 5000;
    case 13:  // Day white fluorescent, the middle of 4600 to 5500
        return 5050;
    case 20:  // D55
    case 1:   // Daylight
    case 9:   // Fine weather
    case 4:   // Flash
    case 18:  // Standard light B
        return 5500;
    case 21:  // D65
    case 19:  // Standard light C
    case 10:  // Cloudy weather
        return 6500;
    case 22:  // D75
    case 11:  // Shade
        return 7500;
    case 12:  // Daylight fluorescent, the middle of 5700 to 7100
        return 6400;
    case 14:  // Cool white fluorescent
    case 2:   // Fluorescent
        return 4150;
    case 15:  // White fluorescent, the middle of 3250 to 3800
        return 3525;
    case 16:  // Warm white fluorescent, the middle of 2600 to 3250
        return 2925;
    default:
        return 0;
    }
}

double temperatureFromXy(double x, double y) {
    const double denominator = 0.1858 - y;
    if (std::abs(denominator) < 1e-9)
        return 50000;
    const double n = (x - 0.3320) / denominator;
    const double temperature = 449 * n * n * n + 3525 * n * n + 6823.3 * n + 5520.33;
    return std::clamp(temperature, 2000.0, 50000.0);
}

double illuminantWeight(const CameraProfile &profile, double temperature) {
    if (!profile.dualIlluminant())
        return 1;
    const double first = illuminantTemperature(profile.illuminant1);
    const double second = illuminantTemperature(profile.illuminant2);
    if (first == 0 || second == 0 || first == second || temperature <= 0)
        return 1;
    return std::clamp((1 / temperature - 1 / second) / (1 / first - 1 / second), 0.0, 1.0);
}

Matrix3 bradfordAdaptation(const Vec3 &fromWhite, const Vec3 &toWhite) {
    static const Matrix3 bradford{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    static const Matrix3 inverse = *inverted(bradford);
    // Both whites at Y = 1, as the DNG SDK's MapWhiteMatrix takes them (from chromaticities), so the
    // clamp below doesn't depend on their scale.
    auto unit = [](const Vec3 &white) {
        return white[1] > 0 ? Vec3{white[0] / white[1], 1, white[2] / white[1]} : white;
    };
    const Vec3 from = multiply(bradford, unit(fromWhite));
    const Vec3 to = multiply(bradford, unit(toWhite));
    // As the DNG SDK's MapWhiteMatrix: negative cone responses count as 0, and each ratio is kept
    // within 0.1 to 10, so an extreme white can't give a wild matrix.
    Vec3 scale{};
    for (int i = 0; i < 3; ++i) {
        const double source = std::max(from[i], 0.0), destination = std::max(to[i], 0.0);
        scale[i] = source > 0 ? std::clamp(destination / source, 0.1, 10.0) : 10.0;
    }
    return multiply(inverse, multiply(diagonal(scale), bradford));
}

std::optional<Matrix3> cameraToXyzD50(const CameraProfile &profile, const Vec3 &givenNeutral, double *temperature) {
    if (!(givenNeutral[0] > 0 && givenNeutral[1] > 0 && givenNeutral[2] > 0)
        || !std::isfinite(givenNeutral[0] + givenNeutral[1] + givenNeutral[2]))
        return std::nullopt;
    // As the DNG SDK, the neutral is scaled so its largest channel is 1.
    const double largest = std::max({givenNeutral[0], givenNeutral[1], givenNeutral[2]});
    const Vec3 cameraNeutral{givenNeutral[0] / largest, givenNeutral[1] / largest, givenNeutral[2] / largest};
    // The illuminant whose white the interpolated color matrix gives for the neutral: found by
    // iterating from D50, which converges in a few steps.
    double found = 5000;
    double weight = illuminantWeight(profile, found);
    std::optional<Matrix3> cameraToXyz;
    for (int step = 0; step < 30; ++step) {
        const Matrix3 colorMatrix = profile.dualIlluminant() ? blend(profile.colorMatrix1, *profile.colorMatrix2, weight)
                                                             : profile.colorMatrix1;
        cameraToXyz = inverted(colorMatrix);
        if (!cameraToXyz)
            return std::nullopt;
        const Vec3 white = multiply(*cameraToXyz, cameraNeutral);
        if (white[1] <= 0 || white[0] + white[1] + white[2] <= 0)
            return std::nullopt;
        const Vec3 xy = xyFromXyz(white);
        const double next = temperatureFromXy(xy[0], xy[1]);
        const bool settled = std::abs(1 / next - 1 / found) < 1e-8;
        found = next;
        weight = illuminantWeight(profile, found);
        if (settled || !profile.dualIlluminant())
            break;
    }
    if (temperature)
        *temperature = found;

    Matrix3 result{};
    if (profile.forwardMatrix1) {
        // Each forward matrix is first scaled, row by row, to map camera white exactly to D50, as the
        // DNG SDK's NormalizeForwardMatrix does.
        auto normalized = [](const Matrix3 &m) {
            const Vec3 white = multiply(m, Vec3{1, 1, 1});
            Matrix3 result = m;
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 3; ++column)
                    result[row * 3 + column] *= white[row] > 0 ? d50White[row] / white[row] : 1;
            return result;
        };
        const Matrix3 forward = profile.dualIlluminant() && profile.forwardMatrix2
                                    ? blend(normalized(*profile.forwardMatrix1), normalized(*profile.forwardMatrix2), weight)
                                    : normalized(*profile.forwardMatrix1);
        result = multiply(forward, diagonal({1 / cameraNeutral[0], 1 / cameraNeutral[1], 1 / cameraNeutral[2]}));
    } else {
        const Matrix3 colorMatrix = profile.dualIlluminant() ? blend(profile.colorMatrix1, *profile.colorMatrix2, weight)
                                                             : profile.colorMatrix1;
        cameraToXyz = inverted(colorMatrix);
        if (!cameraToXyz)
            return std::nullopt;
        const Vec3 white = multiply(*cameraToXyz, cameraNeutral);
        result = multiply(bradfordAdaptation(white, d50White), *cameraToXyz);
    }
    // Scale so the neutral comes out with Y = 1.
    const double y = multiply(result, cameraNeutral)[1];
    if (!(y > 0) || !std::isfinite(y))
        return std::nullopt;
    for (double &value : result)
        value /= y;
    return result;
}

HueSatMap blendHueSatMaps(const HueSatMap &first, const HueSatMap &second, double weight) {
    if (second.isEmpty() || !first.sameShape(second) || first.srgbValues != second.srgbValues || weight >= 1)
        return first;
    HueSatMap result = first;
    for (qsizetype i = 0; i < result.entries.size(); ++i)
        result.entries[i] = float(weight * first.entries[i] + (1 - weight) * second.entries[i]);
    return result;
}

Vec3 applyHueSatMap(const HueSatMap &map, const Vec3 &rgb) {
    // A pixel that isn't finite is left alone: its hue would index nowhere.
    if (map.isEmpty() || !std::isfinite(rgb[0]) || !std::isfinite(rgb[1]) || !std::isfinite(rgb[2]))
        return rgb;
    // Hue in 0..6, as the DNG SDK works it.
    const double r = rgb[0], g = rgb[1], b = rgb[2];
    const double v = std::max({r, g, b});
    const double gap = v - std::min({r, g, b});
    double h = 0, s = 0;
    if (gap > 0 && v > 0) {
        if (r == v) {
            h = (g - b) / gap;
            if (h < 0)
                h += 6;
        } else if (g == v) {
            h = 2 + (b - r) / gap;
        } else {
            h = 4 + (r - g) / gap;
        }
        s = std::min(gap / v, 1.0);
    }

    const double hueScale = map.hues < 2 ? 0 : map.hues / 6.0;
    const double hScaled = h * hueScale;
    int h0 = std::min(int(hScaled), map.hues - 1);
    int h1 = h0 + 1;
    if (h0 >= map.hues - 1) {
        h0 = map.hues - 1;
        h1 = 0;
    }
    const double hFraction = std::clamp(hScaled - h0, 0.0, 1.0);
    const double sScaled = s * (map.saturations - 1);
    const int s0 = std::min(int(sScaled), map.saturations - 2);
    const double sFraction = std::clamp(sScaled - s0, 0.0, 1.0);
    const double vEncoded = map.srgbValues ? srgbEncode(std::max(v, 0.0)) : v;
    int v0 = 0;
    double vFraction = 0;
    if (map.values > 1) {
        const double vScaled = std::clamp(vEncoded, 0.0, 1.0) * (map.values - 1);
        v0 = std::min(int(vScaled), map.values - 2);
        vFraction = std::clamp(vScaled - v0, 0.0, 1.0);
    }

    double shift = 0, satScale = 0, valScale = 0;
    for (int dv = 0; dv < (map.values > 1 ? 2 : 1); ++dv) {
        for (int dh = 0; dh < 2; ++dh) {
            for (int ds = 0; ds < 2; ++ds) {
                const double w = (dv ? vFraction : 1 - vFraction) * (dh ? hFraction : 1 - hFraction)
                                 * (ds ? sFraction : 1 - sFraction);
                if (w == 0)
                    continue;
                const qsizetype at = ((qsizetype(v0 + dv) * map.hues + (dh ? h1 : h0)) * map.saturations + s0 + ds) * 3;
                shift += w * map.entries[at];
                satScale += w * map.entries[at + 1];
                valScale += w * map.entries[at + 2];
            }
        }
    }

    h += shift * 6 / 360;
    if (h < 0)
        h += 6;
    if (h >= 6)
        h -= 6;
    s = std::min(s * satScale, 1.0);
    const double value = map.srgbValues ? srgbDecode(vEncoded * valScale) : v * valScale;

    // Back to RGB.
    const int sector = std::min(int(h), 5);
    const double f = h - sector;
    const double p = value * (1 - s), q = value * (1 - s * f), t = value * (1 - s * (1 - f));
    switch (sector) {
    case 0: return {value, t, p};
    case 1: return {q, value, p};
    case 2: return {p, value, t};
    case 3: return {p, q, value};
    case 4: return {t, p, value};
    default: return {value, p, q};
    }
}

double applyProfileToneCurve(const QList<QPointF> &curve, double x) {
    if (curve.size() < 2 || std::isnan(x))
        return x;
    if (x <= curve.first().x())
        return curve.first().y();
    if (x >= curve.last().x())
        return curve.last().y();
    // Fritsch-Carlson tangents at the two points around x.
    const qsizetype n = curve.size();
    auto secant = [&curve](qsizetype i) {
        return (curve[i + 1].y() - curve[i].y()) / (curve[i + 1].x() - curve[i].x());
    };
    auto tangent = [&](qsizetype i) {
        if (i == 0)
            return secant(0);
        if (i == n - 1)
            return secant(n - 2);
        const double before = secant(i - 1), after = secant(i);
        if (before * after <= 0)
            return 0.0;
        // The weighted harmonic mean keeps the cubic monotone.
        const double h0 = curve[i].x() - curve[i - 1].x(), h1 = curve[i + 1].x() - curve[i].x();
        return 3 * (h0 + h1) / ((2 * h1 + h0) / before + (h1 + 2 * h0) / after);
    };
    const auto upper = std::upper_bound(curve.begin(), curve.end(), x,
                                        [](double value, const QPointF &point) { return value < point.x(); });
    const qsizetype i = std::clamp<qsizetype>(std::distance(curve.begin(), upper) - 1, 0, n - 2);
    const double h = curve[i + 1].x() - curve[i].x();
    const double t = (x - curve[i].x()) / h;
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * curve[i].y() + (t3 - 2 * t2 + t) * h * tangent(i)
           + (-2 * t3 + 3 * t2) * curve[i + 1].y() + (t3 - t2) * h * tangent(i + 1);
}

Vec3 applyProfileRgbTone(const QList<QPointF> &curve, const Vec3 &rgb) {
    if (curve.size() < 2)
        return rgb;
    auto tone = [&curve](double v) { return applyProfileToneCurve(curve, std::clamp(v, 0.0, 1.0)); };
    const double r = std::clamp(rgb[0], 0.0, 1.0), g = std::clamp(rgb[1], 0.0, 1.0), b = std::clamp(rgb[2], 0.0, 1.0);
    // The middle channel, between the two the curve maps, keeps its fraction of the way from one to the other.
    auto between = [](double low, double high, double lowOut, double highOut, double middle) {
        return high > low ? lowOut + (highOut - lowOut) * (middle - low) / (high - low) : lowOut;
    };
    if (r >= g) {
        if (g > b) {
            const double rr = tone(r), bb = tone(b);
            return {rr, between(b, r, bb, rr, g), bb};
        }
        if (b > r) {
            const double bb = tone(b), gg = tone(g);
            return {between(g, b, gg, bb, r), gg, bb};
        }
        const double rr = tone(r), gg = tone(g);
        return {rr, gg, between(g, r, gg, rr, b)};
    }
    if (r >= b) {
        const double gg = tone(g), bb = tone(b);
        return {between(b, g, bb, gg, r), gg, bb};
    }
    if (b > g) {
        const double bb = tone(b), rr = tone(r);
        return {rr, between(r, b, rr, bb, g), bb};
    }
    const double gg = tone(g), rr = tone(r);
    return {rr, gg, between(r, g, rr, gg, b)};
}

const Matrix3 &xyzD50ToProPhoto() {
    static const Matrix3 matrix =
        *inverted({0.7976749, 0.1351917, 0.0313534, 0.2880402, 0.7118741, 0.0000857, 0.0, 0.0, 0.8252100});
    return matrix;
}

std::optional<ProfileTransform> ProfileTransform::prepare(const CameraProfile &profile, const Vec3 &whiteBalance) {
    if (!(whiteBalance[0] > 0 && whiteBalance[1] > 0 && whiteBalance[2] > 0))
        return std::nullopt;
    const Vec3 neutral{1 / whiteBalance[0], 1 / whiteBalance[1], 1 / whiteBalance[2]};
    ProfileTransform transform;
    const auto cameraToXyz = cameraToXyzD50(profile, neutral, &transform.m_temperature);
    if (!cameraToXyz)
        return std::nullopt;
    // Balanced camera RGB is the raw camera RGB times the multipliers: divide them out first, and
    // scale so a balanced white of 1 has Y = 1, whatever scale the multipliers have.
    Matrix3 balancedToXyz = multiply(*cameraToXyz, Matrix3{neutral[0], 0, 0, 0, neutral[1], 0, 0, 0, neutral[2]});
    const double y = multiply(balancedToXyz, Vec3{1, 1, 1})[1];
    if (!(y > 0) || !std::isfinite(y))
        return std::nullopt;
    for (double &value : balancedToXyz)
        value /= y;
    transform.m_cameraToProPhoto = multiply(xyzD50ToProPhoto(), balancedToXyz);
    transform.m_hueSatMap = blendHueSatMaps(profile.hueSatMap1, profile.hueSatMap2,
                                            illuminantWeight(profile, transform.m_temperature));
    transform.m_lookTable = profile.lookTable;
    transform.m_toneCurve = profile.toneCurve;
    return transform;
}

Vec3 ProfileTransform::operator()(const Vec3 &balancedCamera) const {
    Vec3 rgb = multiply(m_cameraToProPhoto, balancedCamera);
    // Kept within 0 to 1, as the DNG SDK pins it before the maps.
    for (double &v : rgb)
        v = std::clamp(v, 0.0, 1.0);
    rgb = applyHueSatMap(m_hueSatMap, rgb);
    rgb = applyHueSatMap(m_lookTable, rgb);
    return applyProfileRgbTone(m_toneCurve, rgb);
}
