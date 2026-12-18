// Decoding, developing, effects, and writing image files.
#include <QScopeGuard>
#include <QtConcurrent>
#include <QPainter>
#include <QPainterPath>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QColorSpace>
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QLockFile>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <cstdint>
#include <functional>
#include <numeric>
#include <limits>
#include <libraw/libraw.h>
#include <lensfun/lensfun.h>
#include <fcntl.h>
#include <tuple>
#include <algorithm>
#include <sys/stat.h>
#include "editor/backend.h"
#include "editor/exportfile.h"
#include "editor/filepicker.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "imaging/autotone.h"
#include "imaging/calibration.h"
#include "imaging/cameraprofile.h"
#include "imaging/cubelut.h"
#include "imaging/scopes.h"
#include "imaging/upright.h"
#include "imaging/curves.h"
#include "architecturefixture.h"
#include "imaging/develop.h"
#include "imaging/defringe.h"
#include "imaging/editfields.h"
#include "imaging/lens.h"
#include "imaging/lensblur.h"
#include "imaging/lensprofile.h"
#include "imaging/masks.h"
#include "imaging/automask.h"
#include "imaging/photo_io.h"
#include "imaging/pixels.h"
#include "imaging/rawdng.h"
#include "imaging/retouch.h"
#include "imaging/spotview.h"
#include "imaging/watermark.h"
#include "platform/theme.h"
#include "ui/photoprovider.h"

#include "test_helpers.h"

using namespace photolab_test;

namespace {
QByteArray readAll(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Glow styles (issue #21): a bright patch on a dark, slightly textured ground, with a midtone ramp
// along the bottom so a whole-image blend shows on midtones too.
QImage glowScene(int width = 240, int height = 160) {
    QImage image(width, height, QImage::Format_ARGB32);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            int tone = 24 + (x * 7 + y * 3) % 9;
            if (y >= height * 7 / 8)
                tone = 40 + 180 * x / width;
            image.setPixel(x, y, qRgb(tone, tone, tone + 4));
        }
    // On multiples of 8, so a copy a quarter or an eighth the size has the patch's edges sharp too.
    const int side = std::max(8, width / 12 / 8 * 8), left = (width - side) / 2 / 8 * 8, top = (height - side) / 2 / 8 * 8;
    for (int y = top; y < top + side; ++y)
        for (int x = left; x < left + side; ++x)
            image.setPixel(x, y, qRgb(255, 252, 245));
    return image;
}

// Photo Lab's Glow before its styles (issue #21), at 4782d5e: effectPixels with only Glow set.
template <typename P>
QImage oldGlow(QImage image, int amount) {
    image.convertTo(P::max == 255 || image.hasAlphaChannel() ? P::format : P::opaqueFormat);
    const double scale = std::max(image.width(), image.height()) / 1000.0;
    QImage map(image.size(), P::grayFormat);
    for (int y = 0; y < image.height(); ++y) {
        const auto *input = reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y));
        auto *output = reinterpret_cast<typename P::Gray *>(map.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int gray = P::gray(input[x]);
            if constexpr (P::max == 255)
                output[x] = (std::max(0, gray - 128) * P::alpha(input[x])) / 255;
            else
                output[x] = typename P::Gray(qRound(std::max(0.0, gray - 128 * P::unit) * P::alpha(input[x]) / P::max));
        }
    }
    const double radius = std::max(5.0, 42 * scale);
    const QSize reduced(std::max(1, qRound(map.width() / radius)), std::max(1, qRound(map.height() / radius)));
    const QImage light = map.scaled(reduced, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .scaled(map.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(P::grayFormat);
    const double glow = amount * 0.009;
    for (int y = 0; y < image.height(); ++y) {
        auto *pixels = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
        const auto *lightRow = reinterpret_cast<const typename P::Gray *>(light.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = pixels[x];
            const double halo = glow * (lightRow[x] / P::unit) / 127.0;
            auto channel = [&](int stored) {
                double value = stored / P::unit;
                value += (255 - value) * halo;
                return std::clamp(qRound(value * P::unit), 0, P::max);
            };
            pixels[x] = P::make(channel(P::red(pixel)), channel(P::green(pixel)), channel(P::blue(pixel)), P::alpha(pixel));
        }
    }
    return image;
}

// Photo Lab's Vignette and Grain before their refinements (issue #21 slice 2), at 4db050f:
// effectPixels with only Vignette and Grain set.
template <typename P>
QImage oldVignetteGrain(QImage image, int vignetteAmount, int grainAmount) {
    image.convertTo(P::max == 255 || image.hasAlphaChannel() ? P::format : P::opaqueFormat);
    const auto grainNoise = [](uint32_t x, uint32_t y) {
        uint32_t bits = (x * 0x9e3779b1u) ^ (y * 0x85ebca77u) ^ 0x632be59bu;
        bits ^= bits >> 16;
        bits *= 0x7feb352du;
        bits ^= bits >> 15;
        return (bits & 0xffffu) / 65535.0 - 0.5;
    };
    const auto vignetteWeight = [](int x, int y, int width, int height) {
        const double dx = (2.0 * x + 1) / width - 1;
        const double dy = (2.0 * y + 1) / height - 1;
        const double edge = std::clamp((dx * dx + dy * dy - 0.20) / 1.55, 0.0, 1.0);
        return edge * edge * (3 - 2 * edge);
    };
    const double vignette = vignetteAmount * 0.008;
    const double grain = grainAmount * 0.52;
    const double grainScale = 1250.0 / std::max(image.width(), image.height());
    for (int y = 0; y < image.height(); ++y) {
        auto *pixels = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = pixels[x];
            const double gray = P::gray(pixel) / P::unit;
            const double midtones = 1 - std::abs(gray - 127.5) / 127.5;
            const double edge = vignette ? vignette * vignetteWeight(x, y, image.width(), image.height()) : 0;
            const double noise = grain ? grain * grainNoise(uint32_t(x * grainScale), uint32_t(y * grainScale))
                * (0.35 + 0.65 * midtones) : 0;
            auto channel = [&](int stored) {
                double value = stored / P::unit;
                value += edge < 0 ? value * edge : (255 - value) * edge;
                return std::clamp(qRound((value + noise) * P::unit), 0, P::max);
            };
            pixels[x] = P::make(channel(P::red(pixel)), channel(P::green(pixel)), channel(P::blue(pixel)), P::alpha(pixel));
        }
    }
    return image;
}

// Grain on a flat midtone gray (where it is strongest), and measures of the noise it adds.
struct GrainField {
    std::vector<double> noise;
    int width = 0, height = 0;
    double at(int x, int y) const { return noise[size_t(y) * width + x]; }
    double deviation() const {
        double sum = 0, squares = 0;
        for (const double n : noise) {
            sum += n;
            squares += n * n;
        }
        return std::sqrt(squares / noise.size() - (sum / noise.size()) * (sum / noise.size()));
    }
    // The correlation of horizontally neighboring pixels: near 1 for grain much coarser than a pixel.
    double neighborCorrelation(int lag = 1) const {
        double product = 0, squares = 0, mean = 0;
        for (const double n : noise)
            mean += n;
        mean /= noise.size();
        for (int y = 0; y < height; ++y)
            for (int x = 0; x + lag < width; ++x) {
                product += (at(x, y) - mean) * (at(x + lag, y) - mean);
                squares += (at(x, y) - mean) * (at(x, y) - mean);
            }
        return product / squares;
    }
};
GrainField grainField(QSize size, int grainSize, int roughness) {
    QImage gray(size, QImage::Format_RGB32);
    gray.fill(qRgb(128, 128, 128));
    Adjustments edits;
    edits.values[Adjustments::Grain] = 40;
    edits.values[Adjustments::GrainSize] = grainSize;
    edits.values[Adjustments::GrainRoughness] = roughness;
    const QImage out = applyEffects(gray, edits);
    GrainField field{{}, size.width(), size.height()};
    field.noise.reserve(size_t(size.width()) * size.height());
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            field.noise.push_back(qGreen(out.pixel(x, y)) - 128);
    return field;
}

// A vignette's darkening of a flat gray frame, 0 to 1 (1 is black).
std::function<double(int, int)> vignetteDarkening(const QImage &out, int gray = 160) {
    return [out, gray](int x, int y) { return (gray - qGreen(out.pixel(x, y))) / double(gray); };
}
QImage vignetted(QSize size, int midpoint = 0, int roundness = 0, int feather = 0, int amount = -100) {
    QImage gray(size, QImage::Format_RGB32);
    gray.fill(qRgb(160, 160, 160));
    Adjustments edits;
    edits.values[Adjustments::Vignette] = amount;
    edits.values[Adjustments::VignetteMidpoint] = midpoint;
    edits.values[Adjustments::VignetteRoundness] = roundness;
    edits.values[Adjustments::VignetteFeather] = feather;
    return applyEffects(gray, edits);
}

// The SHA-256 of an image's pixels, row by row without the padding, with its format.
QByteArray pixelHash(const QImage &image) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArray::number(int(image.format())));
    const qsizetype rowBytes = qsizetype(image.width()) * image.depth() / 8;
    for (int y = 0; y < image.height(); ++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(image.constScanLine(y)), rowBytes));
    return hash.result().toHex();
}
}  // namespace

// A lensfun modifier of the profile, built in the test as Lensfun's documentation shows, to
// check Photo Lab's use of it independently.
struct TestModifier {
    lfDatabase db;
    std::unique_ptr<lfModifier> modifier;
    TestModifier(const Adjustments::LensProfileChoice &choice, QSize size, int flags) {
        db.Load();
        const lfLens *lens = nullptr;
        for (const lfLens *const *l = db.GetLenses(); l && *l && !lens; ++l)
            if (QByteArray((*l)->Model) == choice.model.toUtf8() && std::abs((*l)->CropFactor - choice.cropFactor) < 0.001)
                lens = *l;
        if (!lens)
            return;
        modifier = std::make_unique<lfModifier>(lens, float(choice.cameraCropFactor), size.width(), size.height());
        modifier->Initialize(lens, LF_PF_F32, float(choice.focalLength), float(choice.aperture), 1000, 1, lens->Type,
                             flags, false);
    }
    std::array<float, 6> sources(double x, double y) const {
        alignas(16) float out[6];
        modifier->ApplySubpixelGeometryDistortion(float(x), float(y), 1, 1, out);
        return {out[0], out[1], out[2], out[3], out[4], out[5]};
    }
    double gain(double x, double y) const {
        alignas(16) float value[4] = {1, 0, 0, 0};
        modifier->ApplyColorModification(value, float(x), float(y), 1, 1, LF_CR_1(INTENSITY), 16);
        return value[0];
    }
};

class ImagingTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void adjustmentTableIsConsistent() {
        // One row per control, in enum order, with unique keys and flags and
        // a range that holds the neutral value 0.
        QCOMPARE(int(adjustmentTable.size()), int(Adjustments::Count));
        QSet<QString> keys, flags, labels;
        for (int i = 0; i < Adjustments::Count; ++i) {
            const auto &row = adjustmentTable[i];
            QCOMPARE(int(row.control), i);
            keys << row.key;
            flags << row.flag;
            labels << row.label;
            // The flag is the key in lowercase words: redHue is --red-hue.
            QString flag = "--";
            for (const QChar c : QString(row.key))
                flag += c.isUpper() ? QString("-") + c.toLower() : QString(c);
            QCOMPARE(QString(row.flag), flag);
            QVERIFY(row.minimum <= 0 && row.maximum > 0);
            QCOMPARE(Adjustments::minimum(row.control), row.minimum);
            QCOMPARE(Adjustments::maximum(row.control), row.maximum);
            QVERIFY(row.cliScale > 0 && QString(row.cliUnit).size() > 0);
            QCOMPARE(row.group, i < firstColorControl()    ? AdjustmentGroup::Develop
                                : i < firstEffectControl() ? AdjustmentGroup::Color
                                : i < firstDetailControl() ? AdjustmentGroup::Effects
                                : i < firstLensControl()   ? AdjustmentGroup::Detail
                                : i < firstCalibrationControl() ? AdjustmentGroup::Lens
                                                                : AdjustmentGroup::Calibration);
        }
        QCOMPARE(keys.size(), int(Adjustments::Count));
        QCOMPARE(flags.size(), int(Adjustments::Count));
        QCOMPARE(labels.size(), int(Adjustments::Count));
        QCOMPARE(firstColorControl(), int(Adjustments::RedHue));
        QCOMPARE(firstEffectControl(), int(Adjustments::Texture));
        QCOMPARE(firstDetailControl(), int(Adjustments::SharpenAmount));
        QCOMPARE(firstLensControl(), int(Adjustments::LensDistortion));
        QCOMPARE(firstCalibrationControl(), int(Adjustments::ShadowTint));
        // The radius is stored in tenths from 1.0 px, so its neutral 0 is the usual radius, and the
        // command line takes pixels.
        QCOMPARE(Adjustments::sharpenRadiusPixels(0), 1.0);
        QCOMPARE(Adjustments::sharpenRadiusPixels(adjustmentTable[Adjustments::SharpenRadius].minimum), 0.5);
        QCOMPARE(Adjustments::sharpenRadiusPixels(adjustmentTable[Adjustments::SharpenRadius].maximum), 3.0);
        QCOMPARE(adjustmentTable[Adjustments::SharpenRadius].cliOffset, 1.0);

        // Catalogs store these keys: they never change.
        QStringList stored;
        for (const auto &row : adjustmentTable)
            stored << row.key;
        QStringList mixer;
        for (const char *property : {"Hue", "Saturation", "Luminance", "Gray"})
            for (const char *range : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"})
                mixer << QString(range) + property;
        mixer << "monochrome";
        for (const char *zone : {"shadow", "midtone", "highlight"})
            for (const char *property : {"Hue", "Saturation", "Luminance"})
                mixer << QString(zone) + property;
        mixer << "gradingBlending" << "gradingBalance";
        QCOMPARE(stored, QStringList({"exposure", "contrast", "highlights", "shadows", "whites", "blacks", "saturation",
                                      "vibrance", "warmth", "temperature", "tint"})
                             + mixer + QStringList({"texture", "clarity", "dehaze", "vignette", "grain", "glow",
                                                    "glowStyle", "glowSpread", "glowWarmth", "grainSize",
                                                    "grainRoughness", "vignetteMidpoint", "vignetteRoundness",
                                                    "vignetteFeather",
                                                    "sharpenAmount", "sharpenRadius", "sharpenMasking",
                                                    "noiseReduction", "colorNoiseReduction", "lensDistortion",
                                                    "lensVignetting", "lensVignettingMidpoint", "fringeRedCyan",
                                                    "fringeBlueYellow", "defringePurple", "defringePurpleHue",
                                                    "defringeGreen", "defringeGreenHue", "shadowTint",
                                                    "redPrimaryHue", "redPrimarySaturation", "greenPrimaryHue",
                                                    "greenPrimarySaturation", "bluePrimaryHue",
                                                    "bluePrimarySaturation"}));
        // The ranges the controls always had: exposure in hundredths of an EV.
        QCOMPARE(adjustmentTable[Adjustments::Exposure].minimum, -300);
        QCOMPARE(adjustmentTable[Adjustments::Exposure].maximum, 300);
        QCOMPARE(adjustmentTable[Adjustments::Exposure].cliScale, 100);
        for (const auto control : {Adjustments::Grain, Adjustments::Glow})
            QCOMPARE(adjustmentTable[control].minimum, 0);
        // Glow's styles (issue #21) are a menu of four, named on the command line.
        QCOMPARE(adjustmentTable[Adjustments::GlowStyle].minimum, 0);
        QCOMPARE(adjustmentTable[Adjustments::GlowStyle].maximum, 3);
        QCOMPARE(QString(adjustmentTable[Adjustments::GlowStyle].cliUnit), QString("glow|bloom|halation|diffusion"));
        for (const auto control : {Adjustments::GlowSpread, Adjustments::GlowWarmth, Adjustments::GrainSize,
                                   Adjustments::GrainRoughness, Adjustments::VignetteMidpoint,
                                   Adjustments::VignetteRoundness, Adjustments::VignetteFeather})
            QVERIFY(adjustmentTable[control].minimum == -100 && adjustmentTable[control].maximum == 100);
        // The Effects tab shows each refinement under the control it refines (issue #21).
        QCOMPARE(std::vector<Adjustments::Control>(effectPanelOrder.begin(), effectPanelOrder.end()),
                 (std::vector<Adjustments::Control>{
                     Adjustments::Texture, Adjustments::Clarity, Adjustments::Dehaze, Adjustments::Vignette,
                     Adjustments::VignetteMidpoint, Adjustments::VignetteRoundness, Adjustments::VignetteFeather,
                     Adjustments::Grain, Adjustments::GrainSize, Adjustments::GrainRoughness, Adjustments::Glow,
                     Adjustments::GlowStyle, Adjustments::GlowSpread, Adjustments::GlowWarmth}));
    }

    void appliesAPngsExifOrientation() {
        QTemporaryDir dir;
        // Pixels A B C over D E F; the rows below are each orientation's upright result.
        const QList<QColor> colors{Qt::red, Qt::green, Qt::blue, Qt::cyan, Qt::magenta, Qt::yellow};
        QImage image(3, 2, QImage::Format_RGB32);
        for (int i = 0; i < 6; ++i)
            image.setPixelColor(i % 3, i / 3, colors[i]);
        const QList<QStringList> upright{
            {"ABC", "DEF"}, {"CBA", "FED"}, {"FED", "CBA"}, {"DEF", "ABC"},
            {"AD", "BE", "CF"}, {"DA", "EB", "FC"}, {"FC", "EB", "DA"}, {"CF", "BE", "AD"}};
        const auto letters = [&](const QImage &decoded) {
            QStringList rows;
            for (int y = 0; y < decoded.height(); ++y) {
                QString row;
                for (int x = 0; x < decoded.width(); ++x)
                    row += QChar(char16_t(u'A' + colors.indexOf(decoded.pixelColor(x, y))));
                rows << row;
            }
            return rows;
        };
        for (const bool little : {false, true}) {
            for (int orientation = 1; orientation <= 8; ++orientation) {
                const auto path = dir.filePath(QString("o%1%2.png").arg(orientation).arg(little));
                QVERIFY(writePngWithExif(image, path, exifOrientation(orientation, little)));
                QCOMPARE(pngExifOrientation(path), orientation);
                QCOMPARE(letters(readPhoto(path)), upright[orientation - 1]);
                // A photo cataloged before Photo Lab read eXIf keeps its pixels.
                QCOMPARE(letters(readPhoto(path, false)), upright[0]);
            }
        }
        // eXIf after the image data, which some writers put there, counts too.
        const auto late = dir.filePath("late.png");
        QVERIFY(writePngWithExif(image, late, exifOrientation(6), true));
        QCOMPARE(pngExifOrientation(late), 6);
        QCOMPARE(readPhoto(late).size(), QSize(2, 3));
        // Anything else reads as orientation 1: no eXIf, out of range, the wrong type or count, a
        // truncated or foreign TIFF, or not a PNG.
        const auto plain = dir.filePath("plain.png");
        QVERIFY(image.save(plain));
        QCOMPARE(pngExifOrientation(plain), 1);
        const QList<QByteArray> broken{exifOrientation(0), exifOrientation(9), exifOrientation(6, false, 4),
                                       exifOrientation(6, false, 3, 2), exifOrientation(6).left(20),
                                       QByteArray("XX") + exifOrientation(6).mid(2), QByteArray()};
        for (int i = 0; i < broken.size(); ++i) {
            const auto path = dir.filePath(QString("broken%1.png").arg(i));
            QVERIFY(writePngWithExif(image, path, broken[i]));
            QCOMPARE(pngExifOrientation(path), 1);
            QCOMPARE(letters(readPhoto(path)), upright[0]);
        }
        const auto jpeg = dir.filePath("photo.jpg");
        QVERIFY(image.save(jpeg));
        QCOMPARE(pngExifOrientation(jpeg), 1);
        QCOMPARE(pngExifOrientation(dir.filePath("absent.png")), 1);
    }

    // Issue #13, third slice: Auto tone sets the five tone controls for a balanced range and nothing else.
    void autoTonesTheRange() {
        // A gray ramp from low to high (display values), as wide as asked.
        const auto ramp = [](int low, int high) {
            QImage image(200, 120, QImage::Format_RGB32);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const int v = low + (high - low) * x / (image.width() - 1);
                    image.setPixel(x, y, qRgb(v, v, v));
                }
            return image;
        };
        const auto solid = [](QRgb color) {
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(color);
            return image;
        };
        const auto stats = [](const QImage &image, const Adjustments &edits) {
            const QImage out = developPhoto(image, edits).convertToFormat(QImage::Format_ARGB32);
            std::vector<double> l;
            for (int y = 0; y < out.height(); ++y)
                for (int x = 0; x < out.width(); ++x)
                    if (qAlpha(out.pixel(x, y)) >= 128)
                        l.push_back(qGray(out.pixel(x, y)) / 255.0);
            std::sort(l.begin(), l.end());
            const auto at = [&](double p) { return l[std::size_t(p * double(l.size() - 1) + 0.5)]; };
            return std::array<double, 3>{at(0.005), at(0.5), at(0.995)};
        };
        const auto others = [](const Adjustments &a, const Adjustments &b) {
            for (int c = 0; c < Adjustments::Count; ++c)
                if (std::find(autoToneControls.begin(), autoToneControls.end(), Adjustments::Control(c)) ==
                        autoToneControls.end() && a.values[c] != b.values[c])
                    return false;
            return a.curves == b.curves && a.rotation == b.rotation && a.crop == b.crop;
        };

        const auto clippedShare = [](const QImage &image, const Adjustments &edits) {
            const QImage out = developPhoto(image, edits).convertToFormat(QImage::Format_ARGB32);
            int clipped = 0;
            for (int y = 0; y < out.height(); ++y)
                for (int x = 0; x < out.width(); ++x)
                    clipped += std::max({qRed(out.pixel(x, y)), qGreen(out.pixel(x, y)), qBlue(out.pixel(x, y))}) >= 255;
            return double(clipped) / (out.width() * out.height());
        };
        const auto band = [](int top, int bottom, int split) {
            QImage image(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x) {
                    const int v = y < split ? top + 30 * x / 239 : bottom;
                    image.setPixel(x, y, qRgb(v, v, v));
                }
            return image;
        };

        // Underexposed by three stops or more: lifted as far as the bounds allow, not left alone
        // because the halfway target is out of reach.
        {
            const auto toned = autoTone(ramp(2, 30), {});
            QVERIFY(toned && toned->values[Adjustments::Exposure] >= 200);
        }
        // Underexposed: lifted halfway toward the 46% median, without clipping.
        {
            const QImage image = ramp(8, 70);
            const auto toned = autoTone(image, {});
            QVERIFY(toned && toned->values[Adjustments::Exposure] > 0);
            QCOMPARE(toned->values[Adjustments::Exposure] % 5, 0);
            const auto before = stats(image, {}), after = stats(image, *toned);
            QVERIFY2(after[1] > before[1] + 0.1 && after[1] < 0.46, qPrintable(QString::number(after[1])));
            QVERIFY(clippedShare(image, *toned) <= 0.02);
        }
        // Halfway, not all the way: a mid-dark ramp (median about 31%) ends near 38%, not 46%.
        {
            const QImage image = ramp(30, 130);
            const auto toned = autoTone(image, {});
            QVERIFY(toned);
            const double median = stats(image, *toned)[1];
            QVERIFY2(median > 0.34 && median < 0.43, qPrintable(QString::number(median)));
        }
        // High key, a bright ramp, and nearly white: the key stays, and darkening never pulls the white
        // point below where it was (95% at most).
        for (const auto &[low, high] : {std::pair{199, 235}, std::pair{170, 250}, std::pair{248, 252}}) {
            const QImage image = ramp(low, high);
            const auto toned = autoTone(image, {});
            QVERIFY(toned);
            const auto before = stats(image, {}), after = stats(image, *toned);
            QVERIFY2(after[1] > before[1] - 0.1, qPrintable(QString("%1..%2: median %3 -> %4").arg(low).arg(high).arg(before[1]).arg(after[1])));
            QVERIFY2(after[2] >= std::min(before[2], 0.95) - 0.015,
                     qPrintable(QString("%1..%2: white %3 -> %4").arg(low).arg(high).arg(before[2]).arg(after[2])));
            // Whites only stretches up; it never dims whites.
            QVERIFY(toned->values[Adjustments::Whites] >= 0);
        }
        // Overexposed, its white blown: the 95% cap still lets exposure come down.
        {
            const auto toned = autoTone(ramp(200, 255), {});
            QVERIFY(toned && toned->values[Adjustments::Exposure] < 0);
        }
        // Crowded highlights and a crowded low key reach the Highlights and Shadows limits exactly.
        {
            const auto bright = autoTone(ramp(199, 235), {});
            QVERIFY(bright);
            QCOMPARE(bright->values[Adjustments::Highlights], -60);
            const auto dark = autoTone(band(5, 200, 150), {});
            QVERIFY(dark);
            QCOMPARE(dark->values[Adjustments::Shadows], 50);
        }
        // Color: a saturated blue sky over a dim foreground. A saturated color has a channel at white
        // long before its luminance is near white, so Exposure, Whites, and Shadows together stay
        // within the clipping budget (the image is under 256 pixels, so judged exactly).
        {
            QImage sky(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x)
                    sky.setPixel(x, y, y < 100 ? qRgb(20, 60, 200) : qRgb(30 + x / 8, 25 + x / 8, 20 + x / 8));
            const auto toned = autoTone(sky, {});
            QVERIFY(toned);
            QVERIFY2(clippedShare(sky, *toned) <= 0.011, qPrintable(QString::number(clippedShare(sky, *toned))));
            // Saturated red, dark in luminance: Whites would clip it long before 97%.
            QImage red(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x)
                    red.setPixel(x, y, qRgb(60 + 170 * x / 239, 30, 30));
            const auto redToned = autoTone(red, {});
            QVERIFY(redToned);
            QVERIFY2(clippedShare(red, *redToned) <= 0.011, qPrintable(QString::number(clippedShare(red, *redToned))));
        }
        // Saturation up: deeper Blacks pushes saturated colors to white too, so Blacks also stays within
        // the budget.
        {
            QImage rainbow(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x)
                    rainbow.setPixel(x, y, QColor::fromHsv(x * 359 / 239, 255, 80 + y).rgb());
            Adjustments vivid;
            vivid.values[Adjustments::Saturation] = 50;
            const auto toned = autoTone(rainbow, vivid);
            QVERIFY(toned);
            QVERIFY2(clippedShare(rainbow, *toned) <= clippedShare(rainbow, vivid) + 0.011,
                     qPrintable(QString("%1 -> %2").arg(clippedShare(rainbow, vivid)).arg(clippedShare(rainbow, *toned))));
        }
        // A sunset sky with its red already at white, over a dark foreground: lifting the foreground
        // mustn't turn the sky flat yellow, which a per-pixel count of clipping wouldn't notice.
        {
            QImage sunset(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x)
                    sunset.setPixel(x, y, y < 16 ? qRgb(255, 150, 40) : qRgb(10 + x / 12, 8 + x / 14, 6 + x / 16));
            const auto toned = autoTone(sunset, {});
            QVERIFY(toned);
            const QRgb sky = developPhoto(sunset, *toned).pixel(120, 8);
            QVERIFY2(qGreen(sky) < 200, qPrintable(QString("sky %1,%2,%3").arg(qRed(sky)).arg(qGreen(sky)).arg(qBlue(sky))));
        }
        // But near-white highlights (a warm window, a halo) turning white aren't a color change: a dark
        // scene with 2% of them is still lifted.
        {
            QImage window(240, 160, QImage::Format_RGB32);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x)
                    window.setPixel(x, y, y < 3 ? qRgb(255, 240, 235) : qRgb(10 + x / 8, 9 + x / 9, 8 + x / 10));
            const auto toned = autoTone(window, {});
            QVERIFY(toned && toned->values[Adjustments::Exposure] >= 150);
        }
        // Blown at 4% (5 rows of 120) the photo may still be darkened; at 7% (8 rows) it keeps its white.
        for (const auto &[blownRows, darkened] : {std::pair{5, true}, std::pair{8, false}}) {
            QImage bright = ramp(150, 245);
            for (int y = 0; y < blownRows; ++y)
                for (int x = 0; x < bright.width(); ++x)
                    bright.setPixel(x, y, qRgb(255, 255, 255));
            const auto toned = autoTone(bright, {});
            QVERIFY(toned);
            QVERIFY2((toned->values[Adjustments::Exposure] < 0) == darkened,
                     qPrintable(QString("%1 rows: E %2").arg(blownRows).arg(toned->values[Adjustments::Exposure])));
        }
        // Thin saturated highlights in a large photo: the analysis samples pixels rather than averaging
        // them, so the lines aren't blurred away and the budget holds at full size.
        {
            QImage lines(1024, 768, QImage::Format_RGB32);
            for (int y = 0; y < lines.height(); ++y)
                for (int x = 0; x < lines.width(); ++x)
                    // Irregular columns, about one in six, as in a photo (a regular pattern would alias).
                    lines.setPixel(x, y, (x * 7919u + 13) % 101 < 17 ? qRgb(40, 90, 235)
                                                                    : qRgb(30 + x / 20, 30 + x / 20, 30 + x / 20));
            const auto toned = autoTone(lines, {});
            QVERIFY(toned);
            QVERIFY2(clippedShare(lines, *toned) <= clippedShare(lines, {}) + 0.015,
                     qPrintable(QString("%1 -> %2").arg(clippedShare(lines, {})).arg(clippedShare(lines, *toned))));
        }
        // A product on white: the blown background stays white rather than turning gray.
        {
            QImage product(240, 160, QImage::Format_RGB32);
            product.fill(Qt::white);
            for (int y = 50; y < 110; ++y)
                for (int x = 80; x < 160; ++x)
                    product.setPixel(x, y, qRgb(120, 90, 60));
            const auto toned = autoTone(product, {});
            QVERIFY(toned);
            QCOMPARE(qGray(developPhoto(product, *toned).pixel(5, 5)), 255);
            // And Highlights, which can't bring back a blown area, is left alone.
            QCOMPARE(toned->values[Adjustments::Highlights], 0);
        }
        // A black mat or a night sky doesn't decide the subject's brightness, and a target no exposure
        // reaches (pure color, nothing but black) moves nothing.
        {
            QImage subject(240, 160, QImage::Format_RGB32);
            QImage matted(480, 320, QImage::Format_RGB32);
            matted.fill(Qt::black);
            for (int y = 0; y < 160; ++y)
                for (int x = 0; x < 240; ++x) {
                    const int g = 20 + 60 * x / 239;
                    subject.setPixel(x, y, qRgb(g, g, g));
                    matted.setPixel(x + 120, y + 80, qRgb(g, g, g));
                }
            const auto alone = autoTone(subject, {}), onMat = autoTone(matted, {});
            QVERIFY(alone && onMat);
            // Nor how crowded its highlights are: a bright subject on the mat gets its Highlights.
            {
                QImage bright(480, 320, QImage::Format_RGB32);
                bright.fill(Qt::black);
                for (int y = 0; y < 160; ++y)
                    for (int x = 0; x < 240; ++x) {
                        const int g = 199 + 36 * x / 239;
                        bright.setPixel(x + 120, y + 80, qRgb(g, g, g));
                    }
                const auto toned = autoTone(bright, {});
                QVERIFY(toned);
                QVERIFY2(toned->values[Adjustments::Highlights] <= -50,
                         qPrintable(QString::number(toned->values[Adjustments::Highlights])));
            }
            // Nor crowds its shadows (the mat's black is the black point, so Blacks may do less on it).
            QVERIFY2(onMat->values[Adjustments::Shadows] <= alone->values[Adjustments::Shadows] + 5,
                     qPrintable(QString("%1 vs %2").arg(onMat->values[Adjustments::Shadows]).arg(alone->values[Adjustments::Shadows])));
            // Black means at most 2%: a background of 5 counts as black, one of 10 as the subject.
            for (const auto &[background, black] : {std::pair{5, true}, std::pair{10, false}}) {
                QImage framed = matted;
                for (int y = 0; y < framed.height(); ++y)
                    for (int x = 0; x < framed.width(); ++x)
                        if (x < 120 || x >= 360 || y < 80 || y >= 240)
                            framed.setPixel(x, y, qRgb(background, background, background));
                const auto toned = autoTone(framed, {});
                QVERIFY(toned);
                const int gap = qAbs(toned->values[Adjustments::Exposure] - alone->values[Adjustments::Exposure]);
                QVERIFY2(black ? gap <= 15 : gap > 15, qPrintable(QString("%1: %2").arg(background).arg(gap)));
            }
            QVERIFY2(qAbs(onMat->values[Adjustments::Exposure] - alone->values[Adjustments::Exposure]) <= 15,
                     qPrintable(QString("%1 vs %2").arg(onMat->values[Adjustments::Exposure]).arg(alone->values[Adjustments::Exposure])));
            QImage stars(240, 160, QImage::Format_RGB32);
            stars.fill(qRgb(2, 2, 2));
            for (int k = 0; k < 60; ++k)
                stars.setPixel(k * 37 % 240, k * 53 % 160, qRgb(6, 6, 6));
            // 95% black is still a photo: the small subject on it is exposed.
            {
                QImage mostlyBlack(240, 160, QImage::Format_RGB32);
                mostlyBlack.fill(Qt::black);
                for (int y = 0; y < 40; ++y)
                    for (int x = 0; x < 48; ++x)
                        mostlyBlack.setPixel(x, y, qRgb(20 + x, 20 + x, 20 + x));
                const auto toned = autoTone(mostlyBlack, {});
                QVERIFY(toned && toned->values[Adjustments::Exposure] > 0);
            }
            for (const QImage &plain : {solid(qRgb(0, 0, 255)), solid(qRgb(0, 0, 0)), stars}) {
                const auto toned = autoTone(plain, {});
                QVERIFY(toned);
                for (const auto control : autoToneControls)
                    QCOMPARE(toned->values[control], 0);
            }
        }
        // Low key and backlit: a dark subject under a small light or a bright sky. Brightening never
        // clips more than about 1% more of the photo, so the light and the sky keep their detail.
        for (const QImage &image : {band(5, 200, 150), band(20, 250, 90)}) {
            const auto toned = autoTone(image, {});
            QVERIFY(toned);
            // The backlit sky is above 97% already: Whites never dims it.
            QVERIFY(toned->values[Adjustments::Whites] >= 0);
            QVERIFY(clippedShare(image, *toned) <= clippedShare(image, {}) + 0.02);
            QVERIFY(stats(image, *toned)[1] < 0.35);
        }
        // Low contrast: the range is stretched, black down and white up.
        {
            const QImage image = ramp(90, 160);
            const auto toned = autoTone(image, {});
            QVERIFY(toned);
            QVERIFY(toned->values[Adjustments::Blacks] < 0 && toned->values[Adjustments::Whites] > 0);
            const auto before = stats(image, {}), after = stats(image, *toned);
            QVERIFY(after[2] - after[0] > before[2] - before[0] + 0.05);
        }
        // Full range: black stays black and white stays white, exposure barely moves, black is never
        // lifted, and an evenly toned photo gets no Highlights or Shadows to speak of.
        {
            const QImage image = ramp(0, 255);
            const auto toned = autoTone(image, {});
            QVERIFY(toned);
            QCOMPARE(toned->values[Adjustments::Blacks], 0);
            QVERIFY(toned->values[Adjustments::Whites] >= 0);
            QVERIFY(qAbs(toned->values[Adjustments::Exposure]) <= 25);
            QCOMPARE(toned->values[Adjustments::Highlights], 0);
            QVERIFY(toned->values[Adjustments::Shadows] <= 10);
            const auto s = stats(image, *toned);
            QVERIFY2(s[0] <= 0.03 && s[2] >= 0.96, qPrintable(QString("%1..%2").arg(s[0]).arg(s[2])));
        }
        // Flat gray: exposure alone.
        {
            QImage flat(64, 64, QImage::Format_RGB32);
            flat.fill(qRgb(40, 40, 40));
            const auto toned = autoTone(flat, {});
            QVERIFY(toned && toned->values[Adjustments::Exposure] > 0);
            for (const auto control : {Adjustments::Highlights, Adjustments::Shadows, Adjustments::Whites, Adjustments::Blacks})
                QCOMPARE(toned->values[control], 0);
        }
        // Mostly bright highlights pull Highlights down; deep shadows push Shadows up.
        {
            QImage split = ramp(0, 255);
            for (int y = 0; y < split.height(); ++y)
                for (int x = 0; x < split.width(); ++x)
                    split.setPixel(x, y, x < 60 ? qRgb(8, 8, 8) : x > 140 ? qRgb(245, 245, 245) : qRgb(120, 120, 120));
            const auto toned = autoTone(split, {});
            QVERIFY(toned);
            QVERIFY(toned->values[Adjustments::Highlights] < 0 && toned->values[Adjustments::Highlights] >= -60);
            QVERIFY(toned->values[Adjustments::Shadows] > 0 && toned->values[Adjustments::Shadows] <= 50);
        }
        // Every other setting is kept, and replaced tone values don't matter; deterministic.
        {
            Adjustments edits;
            edits.values[Adjustments::Saturation] = 30;
            edits.values[Adjustments::Temperature] = 20;
            edits.values[Adjustments::Clarity] = 40;
            edits.values[Adjustments::Exposure] = 250;
            edits.values[Adjustments::Whites] = -80;
            edits.curves[Adjustments::RgbCurve] = {{0, 0}, {128, 200}, {255, 255}};
            edits.rotation = 1;
            edits.crop = QRect(0, 0, 50, 50);
            const QImage image = ramp(20, 120);
            const auto toned = autoTone(image, edits);
            QVERIFY(toned && others(*toned, edits));
            Adjustments plainTone = edits;
            for (const auto control : autoToneControls)
                plainTone.values[control] = 0;
            const auto again = autoTone(image, plainTone);
            QVERIFY(again && *again == *toned);
        }
        // Curves are set aside: they don't change what Auto tone finds.
        {
            const QImage image = ramp(20, 120);
            Adjustments curved;
            curved.curves[Adjustments::RgbCurve] = {{0, 0}, {64, 200}, {255, 255}};
            const auto withCurve = autoTone(image, curved), without = autoTone(image, {});
            QVERIFY(withCurve && without);
            QCOMPARE(withCurve->values, without->values);
        }
        // Fixed controls keep their values, and the rest is found around them.
        {
            const QImage image = ramp(8, 70);
            Adjustments given;
            given.values[Adjustments::Exposure] = 50;
            const auto toned = autoTone(image, given, {Adjustments::Exposure});
            const auto free = autoTone(image, {});
            QVERIFY(toned && free);
            QCOMPARE(toned->values[Adjustments::Exposure], 50);
            QVERIFY(free->values[Adjustments::Exposure] > 50);
            // Less exposure leaves the white point lower, so Whites does more to reach 97%.
            QVERIFY2(toned->values[Adjustments::Whites] > free->values[Adjustments::Whites] ||
                         toned->values[Adjustments::Whites] == 100,
                     qPrintable(QString("%1 vs %2").arg(toned->values[Adjustments::Whites]).arg(free->values[Adjustments::Whites])));
        }
        // Transparent pixels don't count, whatever color they hold; nothing at all counts: nothing.
        {
            QImage holes(200, 120, QImage::Format_ARGB32);
            const QImage opaque = ramp(8, 70);
            for (int y = 0; y < 120; ++y)
                for (int x = 0; x < 200; ++x)
                    holes.setPixel(x, y, y % 2 ? qRgba(255, 255, 255, 0) : opaque.pixel(x, y));
            const auto withHoles = autoTone(holes, {}), plain = autoTone(opaque, {});
            QVERIFY(withHoles && plain);
            QVERIFY(qAbs(withHoles->values[Adjustments::Exposure] - plain->values[Adjustments::Exposure]) <= 5);
            QImage clear(10, 10, QImage::Format_ARGB32);
            clear.fill(Qt::transparent);
            QVERIFY(!autoTone(clear, {}));
            QVERIFY(!autoTone(QImage(), {}));
        }
    }

    // Issue #13, second slice: point curves pass through their points, never overshoot, and bend
    // develop's tones channel by channel.
    void bendsTonesThroughPointCurves() {
        using Points = std::vector<QPoint>;
        // Validity: 2 to 16 points from 0 to 255, x strictly increasing; empty is the identity.
        QVERIFY(curveIsValid({}));
        QVERIFY(curveIsValid({{0, 0}, {255, 255}}));
        QVERIFY(!curveIsValid({{0, 0}}));
        QVERIFY(!curveIsValid({{0, 0}, {0, 10}}));
        QVERIFY(!curveIsValid({{10, 0}, {5, 10}}));
        QVERIFY(!curveIsValid({{0, -1}, {255, 255}}));
        QVERIFY(!curveIsValid({{0, 0}, {256, 255}}));
        Points many;
        for (int i = 0; i < 17; ++i)
            many.push_back({i * 15, i * 15});
        QVERIFY(!curveIsValid(many));
        many.pop_back();
        QVERIFY(curveIsValid(many));
        QVERIFY(curveIsIdentity({}) && curveIsIdentity({{0, 0}, {100, 100}, {255, 255}}) && curveIsIdentity({{0, 0}, {255, 255}}));
        QVERIFY(!curveIsIdentity(many));  // On the diagonal, but white moved down to 225.
        QVERIFY(!curveIsIdentity({{0, 10}, {255, 255}}));
        // Text form.
        QVERIFY(parseCurve("0:0, 64:50,255:255") == std::optional<Points>(Points{{0, 0}, {64, 50}, {255, 255}}));
        QCOMPARE(formatCurve({{0, 0}, {64, 50}, {255, 255}}), QString("0:0,64:50,255:255"));
        for (const char *bad : {"", "0:0", "0:0,a:5", "0:0,300:5", "5:0,4:9", "0:0;255:255", "0:0:1,255:255"})
            QVERIFY2(!parseCurve(bad), bad);

        // Through every point, flat outside the ends, identity exact.
        const Points s{{30, 10}, {64, 40}, {128, 128}, {192, 220}, {230, 250}};
        for (const QPoint p : s)
            QVERIFY(qAbs(evaluateCurve(s, p.x() / 255.0) - p.y() / 255.0) < 1e-12);
        QCOMPARE(evaluateCurve(s, 0.0), 10 / 255.0);
        QCOMPARE(evaluateCurve(s, 1.0), 250 / 255.0);
        for (int i = 0; i <= 1000; ++i)
            QCOMPARE(evaluateCurve({}, i / 1000.0), i / 1000.0);
        // Monotone between monotone points, and never past either neighbour: a steep step and a plateau.
        for (const Points &curve : {s, Points{{0, 0}, {100, 10}, {110, 240}, {255, 255}},
                                    Points{{0, 0}, {60, 128}, {200, 128}, {255, 255}}}) {
            double previous = -1;
            for (int i = 0; i <= 2550; ++i) {
                const double x = i / 2550.0, y = evaluateCurve(curve, x);
                QVERIFY2(y >= previous - 1e-12, qPrintable(formatCurve(curve) + " at " + QString::number(x)));
                previous = y;
                for (std::size_t k = 0; k + 1 < curve.size(); ++k)
                    if (x * 255 >= curve[k].x() && x * 255 <= curve[k + 1].x())
                        QVERIFY(y * 255 >= curve[k].y() - 1e-9 && y * 255 <= curve[k + 1].y() + 1e-9);
            }
        }
        // Develop evaluates curves exactly, even a near-vertical step: the 8-bit result is the curve
        // rounded, and the editor's samples are the curve.
        {
            const Points step{{0, 0}, {100, 0}, {101, 255}, {255, 255}};
            QImage ramp(256, 1, QImage::Format_RGB32);
            for (int x = 0; x < 256; ++x)
                ramp.setPixel(x, 0, qRgb(x, x, x));
            Adjustments edits;
            edits.curves[Adjustments::RgbCurve] = step;
            const QImage out = developPhoto(ramp, edits);
            const auto table = curveTable(step, 256);
            for (int x = 0; x < 256; ++x) {
                QCOMPARE(table[std::size_t(x)], evaluateCurve(step, x / 255.0));
                QVERIFY(qAbs(qRed(out.pixel(x, 0)) - evaluateCurve(step, x / 255.0) * 255) <= 0.5 + 1e-9);
            }
        }
        QVERIFY(normalizedCurve({{0, 0}, {80, 80}, {255, 255}}).empty());
        QCOMPARE(normalizedCurve({{0, 0}, {80, 90}, {255, 255}}).size(), std::size_t(3));
        // A falling curve inverts.
        QVERIFY(qAbs(evaluateCurve({{0, 255}, {255, 0}}, 0.25) - 0.75) < 1e-12);

        // Develop: an RGB curve moves gray steps to the curve's values.
        QImage steps(9, 1, QImage::Format_RGB32);
        for (int i = 0; i < 9; ++i)
            steps.setPixel(i, 0, qRgb(std::min(255, i * 32), std::min(255, i * 32), std::min(255, i * 32)));
        Adjustments lifted;
        lifted.curves[Adjustments::RgbCurve] = {{0, 0}, {128, 192}, {255, 255}};
        const QImage curved = developPhoto(steps, lifted);
        for (int i = 0; i < 9; ++i) {
            const int input = std::min(255, i * 32);
            const int expected = qRound(evaluateCurve(lifted.curves[0], input / 255.0) * 255);
            const QRgb p = curved.pixel(i, 0);
            QVERIFY2(qAbs(qRed(p) - expected) <= 1 && qRed(p) == qGreen(p) && qGreen(p) == qBlue(p),
                     qPrintable(QString("%1 -> %2, expected %3").arg(input).arg(qRed(p)).arg(expected)));
        }
        QCOMPARE(qRed(curved.pixel(4, 0)), 192);
        // A Red curve changes only red, after the RGB curve.
        Adjustments red = lifted;
        red.curves[Adjustments::RedCurve] = {{0, 0}, {192, 96}, {255, 255}};
        const QImage reddened = developPhoto(steps, red);
        for (int i = 0; i < 9; ++i) {
            QCOMPARE(qGreen(reddened.pixel(i, 0)), qGreen(curved.pixel(i, 0)));
            QCOMPARE(qBlue(reddened.pixel(i, 0)), qBlue(curved.pixel(i, 0)));
        }
        QCOMPARE(qRed(reddened.pixel(4, 0)), 96);
        // At 16 bits the same curve agrees within a level.
        const QImage deep = developPhoto(steps.convertToFormat(QImage::Format_RGBX64), red, true)
                                .convertToFormat(QImage::Format_RGB32);
        for (int i = 0; i < 9; ++i)
            QVERIFY(qAbs(qRed(deep.pixel(i, 0)) - qRed(reddened.pixel(i, 0))) <= 1);
        // Monotone curves keep develop monotonic at the extremes.
        QImage ramp(256, 1, QImage::Format_RGB32);
        for (int x = 0; x < 256; ++x)
            ramp.setPixel(x, 0, qRgb(x, x, x));
        for (const int exposure : {-300, 300})
            for (const int contrast : {-100, 100})
                for (const int ends : {-100, 100}) {
                    Adjustments edits = red;
                    edits.curves[Adjustments::BlueCurve] = s;
                    edits.values[Adjustments::Exposure] = exposure;
                    edits.values[Adjustments::Contrast] = contrast;
                    edits.values[Adjustments::Whites] = ends;
                    edits.values[Adjustments::Blacks] = -ends;
                    const QImage out = developPhoto(ramp, edits);
                    for (int x = 1; x < 256; ++x) {
                        const QRgb a = out.pixel(x - 1, 0), b = out.pixel(x, 0);
                        QVERIFY(qRed(b) >= qRed(a) && qGreen(b) >= qGreen(a) && qBlue(b) >= qBlue(a));
                    }
                }
    }

    // Issue #13: white balance from a neutral target, and the black and white points on a stepped one.
    // Issue #14: the color mixer changes one range of hues, blending into its neighbours, and leaves
    // gray alone; Vibrance favors muted colors.
    void mixesColorRanges() {
        const auto developed = [](QRgb color, const Adjustments &edits) {
            QImage patch(4, 4, QImage::Format_RGB32);
            patch.fill(color);
            return developPhoto(patch, edits).pixel(1, 1);
        };
        const auto with = [](std::initializer_list<std::pair<Adjustments::Control, int>> values) {
            Adjustments edits;
            for (const auto &[control, value] : values)
                edits.values[control] = value;
            return edits;
        };
        const auto spread = [](QRgb c) {
            return std::max({qRed(c), qGreen(c), qBlue(c)}) - std::min({qRed(c), qGreen(c), qBlue(c)});
        };
        const auto luma = [](QRgb c) { return 0.2126 * qRed(c) + 0.7152 * qGreen(c) + 0.0722 * qBlue(c); };
        const auto hue = [](QRgb c) { return QColor(c).hsvHueF() * 360; };
        const QRgb red = qRgb(200, 40, 40), blue = qRgb(40, 60, 200), gray = qRgb(128, 128, 128);

        // Red Saturation -100 grays red, and leaves blue and gray as they were.
        const auto noRed = with({{Adjustments::RedSaturation, -100}});
        QVERIFY(spread(developed(red, noRed)) <= 1);
        QCOMPARE(developed(blue, noRed), blue);
        QCOMPARE(developed(gray, noRed), gray);

        // A hue of 345 degrees sits between Magenta (300) and Red (360, which is 0), three quarters of
        // the way to Red: each moves it, Red the most, and together they gray it.
        const QRgb rose = qRgb(220, 40, 85);
        QVERIFY(qAbs(hue(rose) - 345) < 1);
        const int roseSpread = spread(rose);
        QVERIFY(spread(developed(rose, with({{Adjustments::RedSaturation, -100}}))) < roseSpread * 0.2);
        QVERIFY(spread(developed(rose, with({{Adjustments::MagentaSaturation, -100}}))) < roseSpread * 0.9);
        QVERIFY(spread(developed(rose, with({{Adjustments::RedSaturation, -100}, {Adjustments::MagentaSaturation, -100}}))) <= 1);

        // A sweep of every hue, saturated and muted.
        std::vector<QRgb> sweep;
        for (int degrees = 0; degrees < 360; ++degrees)
            for (const double saturation : {0.8, 0.3})
                sweep.push_back(QColor::fromHsvF(degrees / 360.0, saturation, 0.8).rgb());

        // The same amount in every range acts as the overall Saturation: the weights sum to 1.
        Adjustments everywhere;
        for (int range = 0; range < Adjustments::MixerRanges; ++range)
            everywhere.values[Adjustments::mixerControl(Adjustments::MixerSaturation, range)] = -50;
        const auto overall = with({{Adjustments::Saturation, -50}});
        for (const QRgb color : sweep) {
            const QRgb a = developed(color, everywhere), b = developed(color, overall);
            QVERIFY2(qAbs(qRed(a) - qRed(b)) <= 1 && qAbs(qGreen(a) - qGreen(b)) <= 1 && qAbs(qBlue(a) - qBlue(b)) <= 1,
                     qPrintable(QString::number(color, 16)));
        }

        // One range changed, neighbouring hues still change smoothly: no step between one degree and
        // the next is much larger than the photo's own.
        for (const auto control : {Adjustments::GreenLuminance, Adjustments::GreenHue, Adjustments::OrangeSaturation}) {
            for (const int amount : {-100, 100}) {
                const auto edits = with({{control, amount}});
                int largest = 0, before = 0;
                for (std::size_t i = 2; i < sweep.size(); ++i) {
                    const QRgb a = developed(sweep[i - 2], edits), b = developed(sweep[i], edits);
                    largest = std::max({largest, qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))});
                    before = std::max({before, qAbs(qRed(sweep[i - 2]) - qRed(sweep[i])),
                                       qAbs(qGreen(sweep[i - 2]) - qGreen(sweep[i])), qAbs(qBlue(sweep[i - 2]) - qBlue(sweep[i]))});
                }
                QVERIFY2(largest <= before + 4, qPrintable(QString("%1 %2: %3 against %4").arg(control).arg(amount).arg(largest).arg(before)));
            }
        }

        // Hue +100 turns red toward orange by up to 30 degrees, -100 toward magenta, keeping its luminance.
        const QRgb warmer = developed(red, with({{Adjustments::RedHue, 100}}));
        QVERIFY2(hue(warmer) > 20 && hue(warmer) <= 31, qPrintable(QString::number(hue(warmer))));
        QVERIFY(qAbs(luma(warmer) - luma(red)) <= 1.5);
        const QRgb cooler = developed(red, with({{Adjustments::RedHue, -100}}));
        QVERIFY2(hue(cooler) < 340 && hue(cooler) >= 329, qPrintable(QString::number(hue(cooler))));
        QVERIFY(qAbs(luma(cooler) - luma(red)) <= 1.5);
        QCOMPARE(developed(blue, with({{Adjustments::RedHue, 100}})), blue);

        // Luminance darkens or lightens the range; gray, and a nearly gray red, barely move.
        const QRgb darker = developed(red, with({{Adjustments::RedLuminance, -100}}));
        const QRgb lighter = developed(red, with({{Adjustments::RedLuminance, 100}}));
        QVERIFY(luma(darker) < luma(red) * 0.6 && luma(lighter) > luma(red) * 1.3);
        QCOMPARE(developed(gray, with({{Adjustments::RedLuminance, 100}})), gray);
        const QRgb pale = qRgb(132, 126, 126);
        QVERIFY(qAbs(luma(developed(pale, with({{Adjustments::RedLuminance, 100}}))) - luma(pale)) <= 3);
        QVERIFY(qAbs(luma(developed(pale, with({{Adjustments::RedHue, 100}}))) - luma(pale)) <= 1);

        // Vibrance lifts a muted color more than a vivid one, and skin less than blue of the same
        // saturation; lowered, it grays the muted color first. Gray never moves.
        const auto gain = [&](QRgb color, int vibrance) {
            return double(spread(developed(color, with({{Adjustments::Vibrance, vibrance}})))) / spread(color);
        };
        const QRgb muted = qRgb(118, 128, 150), skin = QColor::fromHsvF(25 / 360.0, 0.45, 0.85).rgb(),
                   sky = QColor::fromHsvF(215 / 360.0, 0.45, 0.85).rgb();
        QVERIFY(gain(muted, 100) > 1.5 && gain(red, 100) < 1.25);
        QVERIFY2(gain(sky, 100) > gain(skin, 100) + 0.2, qPrintable(QString("%1 %2").arg(gain(sky, 100)).arg(gain(skin, 100))));
        QVERIFY(gain(muted, -100) < 0.6 && gain(red, -100) > gain(muted, -100));
        QCOMPARE(developed(gray, with({{Adjustments::Vibrance, 100}})), gray);
        // Skin protection fades around the hue circle: no seam between reds either side of 0 degrees.
        for (const int vibrance : {100, -100}) {
            const auto scaled = [&](double degrees) {
                QImage patch(1, 1, QImage::Format_RGBA64);
                patch.setPixelColor(0, 0, QColor::fromHsvF(degrees / 360, 0.3f, 0.8f));
                const QColor out = developPhoto(patch, with({{Adjustments::Vibrance, vibrance}}), true).pixelColor(0, 0);
                return out.hsvSaturationF();
            };
            QVERIFY2(qAbs(scaled(359.5) - scaled(0.5)) < 0.005, qPrintable(QString("%1 %2").arg(scaled(359.5)).arg(scaled(0.5))));
        }

        // At 16 bits the mixer gives what it does at 8, within rounding.
        QImage strip(int(sweep.size()), 1, QImage::Format_RGB32);
        for (int x = 0; x < strip.width(); ++x)
            strip.setPixel(x, 0, sweep[x]);
        const auto mixed = with({{Adjustments::GreenHue, 60}, {Adjustments::BlueSaturation, -40},
                                 {Adjustments::RedLuminance, 70}, {Adjustments::Vibrance, 50}});
        const QImage eight = developPhoto(strip, mixed);
        const QImage sixteen = developPhoto(strip, mixed, true).convertToFormat(QImage::Format_RGB32);
        for (int x = 0; x < strip.width(); ++x) {
            const QRgb a = eight.pixel(x, 0), b = sixteen.pixel(x, 0);
            QVERIFY2(qAbs(qRed(a) - qRed(b)) <= 1 && qAbs(qGreen(a) - qGreen(b)) <= 1 && qAbs(qBlue(a) - qBlue(b)) <= 1,
                     qPrintable(QString::number(x)));
        }
    }

    // Issue #14's acceptance: a sampled color on a color chart changes that patch while every other
    // patch, the nearest in hue included, stays within 2 levels. Also the sampled range's selection,
    // and black and white.
    void adjustsASampledChartPatch() {
        // A 24-patch chart's usual sRGB values, six by four, ten pixels a patch.
        const QList<QRgb> patches{
            qRgb(115, 82, 68), qRgb(194, 150, 130), qRgb(98, 122, 157), qRgb(87, 108, 67), qRgb(133, 128, 177),
            qRgb(103, 189, 170), qRgb(214, 126, 44), qRgb(80, 91, 166), qRgb(193, 90, 99), qRgb(94, 60, 108),
            qRgb(157, 188, 64), qRgb(224, 163, 46), qRgb(56, 61, 150), qRgb(70, 148, 73), qRgb(175, 54, 60),
            qRgb(231, 199, 31), qRgb(187, 86, 149), qRgb(8, 133, 161), qRgb(243, 243, 242), qRgb(200, 200, 200),
            qRgb(160, 160, 160), qRgb(122, 122, 121), qRgb(85, 85, 85), qRgb(52, 52, 52)};
        constexpr int orange = 6, orangeYellow = 11, side = 10;
        QImage chart(6 * side, 4 * side, QImage::Format_RGB32);
        for (int i = 0; i < patches.size(); ++i)
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                    chart.setPixel(i % 6 * side + x, i / 6 * side + y, patches[i]);
        const auto patch = [&](const QImage &image, int i) { return image.pixel(i % 6 * side + side / 2, i / 6 * side + side / 2); };
        const auto distance = [](QRgb a, QRgb b) {
            return std::max({qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))});
        };
        const auto spread = [](QRgb c) {
            return std::max({qRed(c), qGreen(c), qBlue(c)}) - std::min({qRed(c), qGreen(c), qBlue(c)});
        };

        // Review of PR #172: the mixer sees the photo as shown, so it adds none of the geometry again:
        // straightened, flipped, and tilted, every pixel is the one shown.
        {
            QImage gradient(400, 300, QImage::Format_ARGB32);
            for (int y = 0; y < 300; ++y)
                for (int x = 0; x < 400; ++x)
                    gradient.setPixel(x, y, qRgb(x * 255 / 400, y * 255 / 300, 128));
            Adjustments warped;
            warped.straighten = -40;
            warped.flipHorizontal = true;
            warped.perspectiveVertical = 80;
            warped.perspectiveHorizontal = -60;
            const QImage shown = orientPhoto(gradient, warped);
            const QImage seen = mixerInput(shown, warped);
            for (const QPoint at : {QPoint(200, 150), QPoint(60, 60), QPoint(340, 240), QPoint(380, 280)})
                QVERIFY2(shown.pixel(at) == seen.pixel(at),
                         qPrintable(QString("%1,%2: %3 seen %4").arg(at.x()).arg(at.y()).arg(shown.pixel(at), 8, 16)
                                        .arg(seen.pixel(at), 8, 16)));
        }

        // Sample Orange as the editor does, from the colors the mixer sees.
        const QImage input = mixerInput(chart, {});
        const QRgb seen = patch(input, orange);
        const auto sample = sampledColor(qRed(seen) / 255.0, qGreen(seen) / 255.0, qBlue(seen) / 255.0);
        QVERIFY(sample);
        QCOMPARE(sample->hue, 29);
        QCOMPARE(sample->width, 10);
        QVERIFY(!sampledColor(0.5, 0.5, 0.48));  // Too gray to sample.

        for (const auto &[hueShift, saturationShift] : {std::pair{0, -100}, std::pair{100, 0}, std::pair{-100, 60}}) {
            Adjustments edits;
            auto color = *sample;
            color.hueShift = hueShift;
            color.saturationShift = saturationShift;
            edits.sampledColors = {color};
            const QImage out = developPhoto(chart, edits);
            QVERIFY2(distance(patch(out, orange), patches[orange]) > 40,
                     qPrintable(QString::number(patch(out, orange), 16)));
            for (int i = 0; i < patches.size(); ++i)
                if (i != orange)
                    QVERIFY2(distance(patch(out, i), patches[i]) <= 2, qPrintable(QString("patch %1").arg(i + 1)));
        }
        // The fixed Orange range, by contrast, moves Orange Yellow too.
        Adjustments band;
        band.values[Adjustments::OrangeSaturation] = -100;
        QVERIFY(distance(patch(developPhoto(chart, band), orangeYellow), patches[orangeYellow]) > 20);

        // Selection: a sampled range around 355 degrees reaches across 0, fades smoothly over its width,
        // and leaves the same hue at a far saturation or value alone.
        Adjustments::SampledColor rose{355, 70, 80, 20, 0, -100, 0};
        Adjustments wrapped;
        wrapped.sampledColors = {rose};
        const auto developed = [](QRgb color, const Adjustments &edits) {
            QImage one(1, 1, QImage::Format_RGB32);
            one.setPixel(0, 0, color);
            return developPhoto(one, edits).pixel(0, 0);
        };
        const auto hsv = [](double h, double sat, double val) { return QColor::fromHsvF(h / 360, sat, val).rgb(); };
        QVERIFY(spread(developed(hsv(355, 0.7, 0.8), wrapped)) <= 1);
        const double across = spread(developed(hsv(5, 0.7, 0.8), wrapped)) / double(spread(hsv(5, 0.7, 0.8)));
        QVERIFY2(across > 0.4 && across < 0.6, qPrintable(QString::number(across)));  // Half way out: cos^2 is 0.5.
        QCOMPARE(developed(hsv(16, 0.7, 0.8), wrapped), hsv(16, 0.7, 0.8));
        QCOMPARE(developed(hsv(355, 0.25, 0.8), wrapped), hsv(355, 0.25, 0.8));
        QCOMPARE(developed(hsv(355, 0.7, 0.3), wrapped), hsv(355, 0.7, 0.3));
        int largest = 0;
        QRgb previous = developed(hsv(320, 0.7, 0.8), wrapped);
        for (int tenth = 3201; tenth <= 3900; ++tenth) {
            const QRgb next = developed(hsv(tenth / 10.0 - (tenth >= 3600 ? 360 : 0), 0.7, 0.8), wrapped);
            largest = std::max(largest, distance(previous, next));
            previous = next;
        }
        QVERIFY2(largest <= 6, qPrintable(QString::number(largest)));
        // Ranges together saturate no further than one at its limit: they never invert a color.
        Adjustments doubled;
        doubled.values[Adjustments::RedSaturation] = -100;
        doubled.sampledColors = {rose};
        QVERIFY(spread(developed(hsv(355, 0.7, 0.8), doubled)) <= 1);

        // Black and white: every patch turns gray at its luma; Blue gray darkens blue and leaves red;
        // Warmth tones the result.
        Adjustments mono;
        mono.values[Adjustments::Monochrome] = 1;
        const QImage gray = developPhoto(chart, mono);
        for (int i = 0; i < patches.size(); ++i) {
            const QRgb c = patch(gray, i);
            QVERIFY(spread(c) == 0);
            const double luma = 0.2126 * qRed(patches[i]) + 0.7152 * qGreen(patches[i]) + 0.0722 * qBlue(patches[i]);
            QVERIFY2(qAbs(qRed(c) - luma) <= 1, qPrintable(QString("patch %1").arg(i + 1)));
        }
        constexpr int blue = 12, red = 14;
        Adjustments darkBlue = mono;
        darkBlue.values[Adjustments::BlueGray] = -100;
        const QImage mixed = developPhoto(chart, darkBlue);
        QVERIFY(qRed(patch(mixed, blue)) < qRed(patch(gray, blue)) - 5);
        QCOMPARE(patch(mixed, red), patch(gray, red));
        QCOMPARE(spread(patch(mixed, blue)), 0);
        Adjustments toned = mono;
        toned.values[Adjustments::Warmth] = 60;
        const QRgb warm = patch(developPhoto(chart, toned), 20);
        QVERIFY(qRed(warm) > qBlue(warm) + 5);

        // At 16 bits all of it gives what it does at 8, within rounding.
        Adjustments all = darkBlue;
        all.sampledColors = {rose, *sample};
        all.sampledColors[1].luminanceShift = 70;
        all.values[Adjustments::Monochrome] = 0;
        for (const int monochrome : {0, 1}) {
            all.values[Adjustments::Monochrome] = monochrome;
            const QImage eight = developPhoto(chart, all);
            const QImage sixteen = developPhoto(chart, all, true).convertToFormat(QImage::Format_RGB32);
            for (int i = 0; i < patches.size(); ++i)
                QVERIFY2(distance(patch(eight, i), patch(sixteen, i)) <= 1, qPrintable(QString("patch %1").arg(i + 1)));
        }
    }

    // Issue #237: with every calibration control at 0 the stage is skipped: the image isn't even
    // detached, so the develop is byte for byte what it was before calibration existed, at both depths
    // and whatever else is set. The primaries' matrix is then exactly the identity.
    void calibrationAtZeroIsSkipped() {
        QCOMPARE(calibration::primariesMatrix({}), (std::array<double, 9>{1, 0, 0, 0, 1, 0, 0, 0, 1}));
        Adjustments others;
        for (int c = 0; c < firstCalibrationControl(); ++c)
            others.values[c] = adjustmentTable[c].maximum / 3;
        QVERIFY(!calibration::active(Adjustments{}) && !calibration::active(others));
        for (const QImage::Format format : {QImage::Format_ARGB32, QImage::Format_RGB32, QImage::Format_RGBA64,
                                            QImage::Format_RGBX64}) {
            const QImage chart = calibrationChart().convertToFormat(format);
            QImage image = chart;
            calibration::apply(image, others);
            QCOMPARE(image.constBits(), chart.constBits());
            QCOMPARE(image.cacheKey(), chart.cacheKey());
        }
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c) {
            Adjustments one;
            one.values[c] = 1;
            QVERIFY(calibration::active(one));
        }
    }

    // Issue #237: the hue and saturation of the primaries are a matrix whose rows sum to 1, so a
    // neutral stays neutral (to 1e-12 in linear light), and it never collapses: every combination of
    // the six controls at -100, 0, and 100 keeps a determinant well above 0, and each primary keeps
    // some of itself.
    void calibrationMatrixKeepsNeutrals() {
        double smallest = 1;
        for (int combination = 0; combination < 729; ++combination) {
            Adjustments edits;
            int rest = combination;
            for (int c = Adjustments::RedPrimaryHue; c <= Adjustments::BluePrimarySaturation; ++c, rest /= 3)
                edits.values[c] = (rest % 3 - 1) * 100;
            const auto m = calibration::primariesMatrix(edits);
            for (int row = 0; row < 3; ++row)
                QVERIFY(qAbs(m[row * 3] + m[row * 3 + 1] + m[row * 3 + 2] - 1) < 1e-12);
            for (int p = 0; p < 3; ++p)
                QVERIFY(m[p * 3 + p] > 0.3);
            const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
                               m[2] * (m[3] * m[7] - m[4] * m[6]);
            smallest = std::min(smallest, det);
            for (const double level : {0.0, 0.002, 0.18, 0.5, 1.0}) {
                const auto gray = calibration::calibrateLinear({level, level, level}, edits);
                QVERIFY(qAbs(gray[0] - level) < 1e-12 && qAbs(gray[1] - level) < 1e-12 && qAbs(gray[2] - level) < 1e-12);
            }
        }
        QVERIFY2(smallest > 0.1, qPrintable(QString::number(smallest)));
        // Each primary's hue mixes in its neighbour: red toward green (orange) when positive, toward blue
        // (magenta) when negative.
        Adjustments orange;
        orange.values[Adjustments::RedPrimaryHue] = 100;
        const auto towardGreen = calibration::calibrateLinear({1, 0, 0}, orange);
        QVERIFY(towardGreen[1] > 0.15 && qAbs(towardGreen[2]) < 1e-12);
        orange.values[Adjustments::RedPrimaryHue] = -100;
        const auto towardBlue = calibration::calibrateLinear({1, 0, 0}, orange);
        QVERIFY(towardBlue[2] > 0.15 && qAbs(towardBlue[1]) < 1e-12);
    }

    // Issue #237's acceptance: on a color chart, each primary's hue and saturation move that primary's
    // patch their way, further than the other primaries' patches move, while every gray patch stays
    // within 1 level of 255 in every channel (the stated tolerance), at 8 and 16 bits, in sRGB and in
    // Display P3's working space, and from a camera RAW developed with and without a camera profile.
    // Shadows tint tints the dark grays magenta or green and barely touches the light ones.
    void calibrationMovesTheChartsPrimaries() {
        QTemporaryDir dir;
        SyntheticDng camera;
        camera.width = 8 * 16;
        camera.height = 2 * 16;
        camera.scene = calibrationCameraChart();
        QVERIFY(writeSyntheticDng(dir.filePath("chart.dng"), camera));
        // A profile for the synthetic camera: its own color matrix and a gentle tone curve.
        const ProfileRead profile = readProfile(syntheticDcp({
            {50708, {2, {}, "Testmaker Bayer 1"}},
            {50721, {10, {1, -0.3, -0.1, -0.4, 1.3, 0.1, -0.1, 0.2, 0.6}, {}}},
            {50778, {3, {21}, {}}},
            {50936, {2, {}, "Calibration test"}},
            {50940, {11, {0, 0, 0.25, 0.22, 0.75, 0.78, 1, 1}, {}}},
        }));
        QCOMPARE(int(profile.status), int(ProfileStatus::Read));
        struct Source {
            const char *name;
            QImage image;
            bool highBitDepth;
        };
        const QImage chart = calibrationChart();
        QImage wide = chart.convertToFormat(QImage::Format_RGBA64);
        wide.setColorSpace(QColorSpace::SRgb);
        wide.convertToColorSpace(QColorSpace(QColorSpace::DisplayP3));
        const QList<Source> sources{
            {"sRGB, 8 bits", chart, false},
            {"sRGB, 16 bits", chart, true},
            {"Display P3, 16 bits", wide, true},
            {"RAW, built-in color", readPhoto(dir.filePath("chart.dng")), false},
            {"RAW, built-in color, 16 bits", readPhoto(dir.filePath("chart.dng"), true, true), true},
            {"RAW, camera profile", readPhoto(dir.filePath("chart.dng"), true, false, ExportProfile::SRgb, &profile), false},
            {"RAW, camera profile, 16 bits", readPhoto(dir.filePath("chart.dng"), true, true, ExportProfile::SRgb, &profile), true},
        };
        // Through the camera, the patches are near what the chart says: grays gray, red red, and so on.
        const QImage built = sources[3].image, profiled = sources[5].image;
        QVERIFY(!built.isNull() && !profiled.isNull() && built.size() == chart.size());
        QVERIFY(pixelHash(built) != pixelHash(profiled));
        for (const QImage &raw : {built, profiled}) {
            for (int i = 0; i < calibrationGrays; ++i) {
                const auto c = chartPatch(raw, i);
                QVERIFY2(std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}) < 6, qPrintable(QString::number(i)));
            }
            for (int p = 0; p < 3; ++p) {
                const auto c = chartPatch(raw, calibrationRed + p);
                QVERIFY2(c[p] > c[(p + 1) % 3] + 30 && c[p] > c[(p + 2) % 3] + 30, qPrintable(QString::number(p)));
            }
        }
        for (const Source &source : sources) {
            Adjustments edits;
            edits.values[Adjustments::Exposure] = 20;
            edits.values[Adjustments::Contrast] = 10;
            const QImage base = developPhoto(source.image, edits, source.highBitDepth);
            for (int c = Adjustments::RedPrimaryHue; c <= Adjustments::BluePrimarySaturation; ++c)
                for (const int value : {-100, -40, 40, 100}) {
                    Adjustments calibrated = edits;
                    calibrated.values[c] = value;
                    const QString why = calibrationMoves(base, developPhoto(source.image, calibrated, source.highBitDepth), c, value);
                    QVERIFY2(why.isEmpty(), qPrintable(QString("%1, %2 at %3: %4").arg(source.name)
                                                           .arg(adjustmentTable[c].label).arg(value).arg(why)));
                }
            // All six together keep the grays too.
            Adjustments all = edits;
            for (int c = Adjustments::RedPrimaryHue; c <= Adjustments::BluePrimarySaturation; ++c)
                all.values[c] = c % 2 ? 100 : -100;
            QVERIFY2(calibrationMoves(base, developPhoto(source.image, all, source.highBitDepth),
                                      Adjustments::ShadowTint, 0).isEmpty(), source.name);
            for (int i = 0; i < calibrationGrays; ++i) {
                const auto before = chartPatch(base, i), after = chartPatch(developPhoto(source.image, all, source.highBitDepth), i);
                for (int ch = 0; ch < 3; ++ch)
                    QVERIFY2(qAbs(after[ch] - before[ch]) <= 1, qPrintable(QString("%1, gray %2").arg(source.name).arg(i)));
            }
            // Shadows tint: magenta (green down) when positive, green when negative, most in the shadows.
            for (const int tint : {-100, 100}) {
                Adjustments tinted = edits;
                tinted.values[Adjustments::ShadowTint] = tint;
                const QImage out = developPhoto(source.image, tinted, source.highBitDepth);
                const auto shift = [&](int i) {
                    const auto before = chartPatch(base, i), after = chartPatch(out, i);
                    return (after[1] - before[1]) - ((after[0] - before[0]) + (after[2] - before[2])) / 2;
                };
                const double dark = shift(5), light = shift(0);
                QVERIFY2(tint > 0 ? dark < -4 : dark > 4, qPrintable(QString("%1: %2").arg(source.name).arg(dark)));
                QVERIFY2(qAbs(light) < 1.5 && qAbs(light) < qAbs(dark) / 3,
                         qPrintable(QString("%1: %2").arg(source.name).arg(light)));
            }
        }
        // 16 bits match 8 within a level.
        Adjustments all;
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            all.values[c] = (c % 3 - 1) * 70;
        const QImage eight = developPhoto(chart, all), sixteen = developPhoto(chart, all, true);
        for (int i = 0; i < 16; ++i) {
            const auto a = chartPatch(eight, i), b = chartPatch(sixteen, i);
            for (int ch = 0; ch < 3; ++ch)
                QVERIFY2(qAbs(a[ch] - b[ch]) <= 1, qPrintable(QString::number(i)));
        }
        // Calibration comes after the look and before the tone: the mixer and Auto tone see it.
        Adjustments red;
        red.values[Adjustments::RedPrimaryHue] = 100;
        QVERIFY(chartPatch(mixerInput(chart, red), calibrationRed) != chartPatch(mixerInput(chart, {}), calibrationRed));
    }

    // Issue #15: a paste takes only the chosen fields, and a photo keeps its own framing unless
    // rotation or crop is chosen; a chosen crop keeps its place as fractions of each photo.
    // Issue #17 slice 2: straighten and flip turn about the photo's center and keep its size; the
    // transform the editor maps points with is the one pixels move by.
    void straightensAndFlipsAboutTheCenter() {
        const QSizeF canvas(200, 100);
        Adjustments flipped;
        flipped.flipHorizontal = true;
        QCOMPARE(geometryTransform(canvas, flipped).map(QPointF(10, 20)), QPointF(190, 20));
        flipped.flipVertical = true;
        QCOMPARE(geometryTransform(canvas, flipped).map(QPointF(10, 20)), QPointF(190, 80));
        Adjustments turned;
        turned.straighten = 450;  // 45 degrees, clockwise on screen.
        const QPointF moved = geometryTransform(canvas, turned).map(QPointF(150, 50));
        QVERIFY(qAbs(moved.x() - (100 + 50 * M_SQRT1_2)) < 1e-9 && qAbs(moved.y() - (50 + 50 * M_SQRT1_2)) < 1e-9);
        QCOMPARE(geometryTransform(canvas, turned).map(QPointF(100, 50)), QPointF(100, 50));
        // Flipped, then turned.
        Adjustments both = turned;
        both.flipHorizontal = true;
        QCOMPARE(geometryTransform(canvas, both).map(QPointF(150, 50)), geometryTransform(canvas, turned).map(QPointF(50, 50)));

        // A flip moves pixels exactly; none is the photo itself.
        QImage photo(5, 3, QImage::Format_ARGB32);
        photo.fill(Qt::black);
        photo.setPixelColor(1, 0, Qt::red);
        QCOMPARE(applyGeometry(photo, Adjustments{}), photo);
        const QImage mirrored = applyGeometry(photo, flipped);
        QCOMPARE(mirrored.size(), photo.size());
        QCOMPARE(mirrored.pixelColor(3, 2), QColor(Qt::red));

        // Straightened, the size stays and the crop lies inside it: nothing from outside the photo
        // shows, at 8 and at 16 bits, at full size and at a preview's.
        QImage white(601, 401, QImage::Format_RGB32);
        white.fill(Qt::white);
        for (const int angle : {7, -133, 450, -450}) {
            Adjustments edits;
            edits.straighten = angle;
            edits.crop = constrainCrop({}, white.size(), angle);
            QVERIFY(cropInsidePhoto(edits.crop, white.size(), angle));
            for (const bool deep : {false, true}) {
                for (const qreal scale : {1.0, 0.37}) {
                    const QImage source = scale == 1 ? white : white.scaled(white.size() * scale, Qt::IgnoreAspectRatio,
                                                                            Qt::SmoothTransformation);
                    // The editor's preview: developed from a smaller original, cropped against the
                    // full-size canvas.
                    const QImage developed = scale == 1 ? developPhoto(source, edits, deep)
                                                        : cropPhoto(developBasePhoto(source, edits, deep), edits.crop, white.size());
                    for (int y = 0; y < developed.height(); ++y)
                        for (int x = 0; x < developed.width(); ++x) {
                            const QColor c = developed.pixelColor(x, y);
                            QVERIFY2(c.alpha() == 255 && c.red() >= 250 && c.green() >= 250,
                                     qPrintable(QString("%1 at %2,%3, angle %4, scale %5").arg(c.name(QColor::HexArgb))
                                                    .arg(x).arg(y).arg(angle).arg(scale)));
                        }
                }
            }
        }
    }

    // Issue #17 slice 3: perspective tilts the plane about the center, after straighten; warpPoint is
    // the transform without the flips, unwarpPoint its inverse, and the stated directions hold.
    void tiltsThePerspectiveAboutTheCenter() {
        const QSizeF canvas(300, 200);
        const QPointF center(150, 100);
        QRandomGenerator random(17);
        for (int i = 0; i < 2000; ++i) {
            const PhotoWarp warp{random.bounded(-450, 451), random.bounded(-100, 101), random.bounded(-100, 101)};
            const QPointF point(random.bounded(300.0), random.bounded(200.0));
            const QPointF shown = warpPoint(point, canvas, warp);
            const auto back = unwarpPoint(shown, canvas, warp);
            QVERIFY(back && QLineF(*back, point).length() < 1e-6);
            QVERIFY(QLineF(warpPoint(center, canvas, warp), center).length() < 1e-9);
            // The transform the renderer draws with is the same map, after the flips.
            Adjustments edits;
            edits.straighten = warp.straighten;
            edits.perspectiveVertical = warp.vertical;
            edits.perspectiveHorizontal = warp.horizontal;
            edits.flipHorizontal = random.bounded(2);
            edits.flipVertical = random.bounded(2);
            const QPointF flipped(edits.flipHorizontal ? 300 - point.x() : point.x(),
                                  edits.flipVertical ? 200 - point.y() : point.y());
            QVERIFY(QLineF(geometryTransform(canvas, edits).map(point), warpPoint(flipped, canvas, warp)).length() < 1e-6);
        }
        // Positive vertical widens the top and narrows the bottom; positive horizontal heightens the
        // right side.
        const auto span = [&](QPointF a, QPointF b, PhotoWarp warp) {
            return QLineF(warpPoint(a, canvas, warp), warpPoint(b, canvas, warp)).length();
        };
        QVERIFY(span({0, 0}, {300, 0}, {0, 40, 0}) > 300 && span({0, 200}, {300, 200}, {0, 40, 0}) < 300);
        QVERIFY(span({300, 0}, {300, 200}, {0, 0, 40}) > 200 && span({0, 0}, {0, 200}, {0, 0, 40}) < 200);
        // A line through the center along an axis stays on it.
        QCOMPARE(warpPoint({150, 10}, canvas, {0, 70, -30}).x(), 150.0);
    }

    // A quarter turn of a corrected photo shows the same photo turned, and a flip in the crop tool
    // the same photo mirrored: the stored values change as turnPerspective and the crop tool say.
    void turnsAndFlipsKeepThePerspective() {
        const QSize photo(300, 200);
        QRandomGenerator random(18);
        for (int i = 0; i < 500; ++i) {
            Adjustments edits;
            edits.rotation = random.bounded(4);
            edits.straighten = random.bounded(-450, 451);
            edits.perspectiveVertical = random.bounded(-100, 101);
            edits.perspectiveHorizontal = random.bounded(-100, 101);
            edits.flipHorizontal = random.bounded(2);
            edits.flipVertical = random.bounded(2);
            const QSize canvas = rotatedSize(photo, edits.rotation);
            const QPointF point(random.bounded(double(photo.width())), random.bounded(double(photo.height())));
            const auto shownBy = [&](const Adjustments &e) {
                const QTransform turn = QImage::trueMatrix(QTransform().rotate(90 * e.rotation), photo.width(), photo.height());
                return geometryTransform(QSizeF(rotatedSize(photo, e.rotation)), e).map(turn.map(point));
            };
            const QPointF before = shownBy(edits);
            for (const bool clockwise : {true, false}) {
                Adjustments turned = edits;
                turned.rotation = (edits.rotation + (clockwise ? 1 : 3)) % 4;
                std::swap(turned.flipHorizontal, turned.flipVertical);
                std::tie(turned.perspectiveVertical, turned.perspectiveHorizontal) =
                    turnPerspective(edits.perspectiveVertical, edits.perspectiveHorizontal, clockwise);
                const QTransform quarter =
                    QImage::trueMatrix(QTransform().rotate(clockwise ? 90 : 270), canvas.width(), canvas.height());
                QVERIFY2(QLineF(shownBy(turned), quarter.map(before)).length() < 1e-6,
                         qPrintable(QString("clockwise %1").arg(clockwise)));
            }
            // Mirroring what's shown: the flip toggles, and the angle and that axis's tilt change sign.
            Adjustments mirrored = edits;
            mirrored.flipHorizontal = !edits.flipHorizontal;
            mirrored.straighten = -edits.straighten;
            mirrored.perspectiveHorizontal = -edits.perspectiveHorizontal;
            const QPointF across = shownBy(mirrored);
            QVERIFY(qAbs(across.x() - (canvas.width() - before.x())) < 1e-6 && qAbs(across.y() - before.y()) < 1e-6);
            mirrored = edits;
            mirrored.flipVertical = !edits.flipVertical;
            mirrored.straighten = -edits.straighten;
            mirrored.perspectiveVertical = -edits.perspectiveVertical;
            const QPointF down = shownBy(mirrored);
            QVERIFY(qAbs(down.x() - before.x()) < 1e-6 && qAbs(down.y() - (canvas.height() - before.y())) < 1e-6);
        }
    }

    // The crop of a tilted photo: inside it, stable, of its aspect when locked, and nothing from
    // outside the photo shows at full size or at a preview's scale.
    void constrainsTheCropInsideTheTiltedPhoto() {
        QRandomGenerator random(19);
        for (int i = 0; i < 4000; ++i) {
            const QSize canvas(1 + random.bounded(2000), 1 + random.bounded(2000));
            const PhotoWarp warp{random.bounded(-450, 451), random.bounded(-100, 101), random.bounded(-100, 101)};
            const int x = random.bounded(canvas.width()), y = random.bounded(canvas.height());
            const QRect crop = random.bounded(4) == 0 ? QRect()
                : QRect(x, y, 1 + random.bounded(canvas.width() - x), 1 + random.bounded(canvas.height() - y));
            const QSize aspect = random.bounded(3) == 0 ? QSize(1 + random.bounded(16), 1 + random.bounded(16)) : QSize();
            const QRect once = constrainCrop(crop, canvas, warp, aspect);
            QVERIFY2(once.isNull() || cropInsidePhoto(once, canvas, warp),
                     qPrintable(QString("%1x%2 %3/%4/%5").arg(canvas.width()).arg(canvas.height())
                                    .arg(warp.straighten).arg(warp.vertical).arg(warp.horizontal)));
            QCOMPARE(constrainCrop(once, canvas, warp, aspect), once);
            // A crop already inside is kept as it is; one shrunk takes the aspect.
            const bool kept = !crop.isEmpty() && cropInsidePhoto(crop, canvas, warp);
            if (!kept && !aspect.isEmpty() && !once.isNull() && once.width() > 50 && once.height() > 50)
                // To the pixel: within one of each side's rounding.
                QVERIFY(qAbs(once.width() * aspect.height() - once.height() * aspect.width()) <= aspect.width() + aspect.height());
        }
        // Large photos always get a crop, and a sizable one.
        for (const PhotoWarp warp : {PhotoWarp{0, 100, 0}, PhotoWarp{0, -100, 100}, PhotoWarp{450, 100, -100}}) {
            const QRect whole = constrainCrop({}, QSize(6000, 4000), warp);
            QVERIFY(whole.width() > 1500 && whole.height() > 1000);
        }
        QImage white(601, 401, QImage::Format_RGB32);
        white.fill(Qt::white);
        for (const PhotoWarp warp : {PhotoWarp{0, 100, 0}, PhotoWarp{0, 0, -100}, PhotoWarp{-77, 60, 45}, PhotoWarp{450, 100, -100}, PhotoWarp{-450, -100, 100}, PhotoWarp{0, -100, -100}, PhotoWarp{3, 100, 100}}) {
            Adjustments edits;
            edits.straighten = warp.straighten;
            edits.perspectiveVertical = warp.vertical;
            edits.perspectiveHorizontal = warp.horizontal;
            edits.crop = constrainCrop({}, white.size(), warp);
            for (const bool deep : {false, true}) {
                for (const qreal scale : {1.0, 0.37, 0.21, 0.13}) {
                    const QImage source = scale == 1 ? white : white.scaled(white.size() * scale, Qt::IgnoreAspectRatio,
                                                                            Qt::SmoothTransformation);
                    const QImage developed = scale == 1 ? developPhoto(source, edits, deep)
                                                        : cropPhoto(developBasePhoto(source, edits, deep), edits.crop, white.size());
                    for (int y = 0; y < developed.height(); ++y)
                        for (int x = 0; x < developed.width(); ++x) {
                            const QColor c = developed.pixelColor(x, y);
                            QVERIFY2(c.alpha() == 255 && c.red() >= 250 && c.green() >= 250,
                                     qPrintable(QString("%1 at %2,%3, warp %4/%5/%6, scale %7").arg(c.name(QColor::HexArgb))
                                                    .arg(x).arg(y).arg(warp.straighten).arg(warp.vertical)
                                                    .arg(warp.horizontal).arg(scale)));
                        }
                }
            }
        }
    }

    // Guided perspective and Level: lines the warp would bring upright and level give that warp back,
    // to the whole value; two upright lines leave the horizontal tilt as it was.
    void solvesTheWarpFromGuideLines() {
        const QSize size(900, 600);
        for (const PhotoWarp correction : {PhotoWarp{23, 35, -12}, PhotoWarp{-61, -48, 30}, PhotoWarp{0, 80, 0}}) {
            const QList<GuideLine> lines = architectureFixture(size, correction).guides;
            const PhotoWarp all = solveGuides(lines, QSizeF(size), {}, {true, true, true});
            QVERIFY2(qAbs(all.straighten - correction.straighten) <= 1 && qAbs(all.vertical - correction.vertical) <= 1 &&
                         qAbs(all.horizontal - correction.horizontal) <= 1,
                     qPrintable(QString("%1/%2/%3").arg(all.straighten).arg(all.vertical).arg(all.horizontal)));
        }
        // Two upright lines: straighten and vertical, with horizontal kept.
        const auto upright = architectureFixture(size, {40, -55, 0}).guides.mid(0, 2);
        const PhotoWarp two = solveGuides(upright, QSizeF(size), {0, 0, 0}, {true, true, false});
        QVERIFY2(qAbs(two.straighten - 40) <= 1 && qAbs(two.vertical + 55) <= 1 && two.horizontal == 0,
                 qPrintable(QString("%1/%2/%3").arg(two.straighten).arg(two.vertical).arg(two.horizontal)));
        // Level: one line, the straighten only, keeping the perspective given.
        const QList<GuideLine> level{{QPointF(100, 300), QPointF(800, 300 + 700 * std::tan(qDegreesToRadians(3.0))), false}};
        const PhotoWarp leveled = solveGuides(level, QSizeF(size), {0, 20, -10}, {true, false, false});
        QCOMPARE(leveled.vertical, 20);
        QCOMPARE(leveled.horizontal, -10);
        const QPointF a = warpPoint(level[0].from, QSizeF(size), leveled), b = warpPoint(level[0].to, QSizeF(size), leveled);
        QVERIFY2(qAbs(qRadiansToDegrees(std::atan2(b.y() - a.y(), b.x() - a.x()))) < 0.1, qPrintable(QString::number(leveled.straighten)));
        // Review of PR #172: two lines along one edge can't tell a tilt; the straighten only.
        const GuideLine edge{QPointF(300, 100), QPointF(320, 500), true};
        const PhotoWarp alongOne = solveGuides({edge, edge}, QSizeF(size), {0, 0, 0}, {true, true, false});
        QCOMPARE(alongOne.vertical, 0);
        QVERIFY(qAbs(alongOne.straighten - qRound(qRadiansToDegrees(std::atan2(20.0, 400.0)) * 10)) <= 1);
        const GuideLine near{QPointF(310, 100), QPointF(330, 500), true};
        WarpAxes able;
        QCOMPARE(solveGuides({edge, near}, QSizeF(size), {0, 0, 0}, {true, true, false}, &able).vertical, 0);
        QVERIFY(able.straighten && !able.vertical && !able.horizontal);
        // Reviews of PR #174: close strokes that wobble, crossing on the photo or not, near its middle
        // or an edge, tell no tilt either.
        for (const auto &[first, second] : {
                 std::pair{GuideLine{QPointF(300, 200), QPointF(300, 350), true}, GuideLine{QPointF(300, 200), QPointF(303, 350), true}},
                 std::pair{GuideLine{QPointF(300, 200), QPointF(300, 350), true}, GuideLine{QPointF(302, 200), QPointF(297, 350), true}},
                 std::pair{GuideLine{QPointF(300, 100), QPointF(300, 350), true}, GuideLine{QPointF(300, 100), QPointF(307, 350), true}},
                 std::pair{GuideLine{QPointF(700, 100), QPointF(700, 400), true}, GuideLine{QPointF(704, 100), QPointF(711, 400), true}},
                 std::pair{GuideLine{QPointF(200, 300), QPointF(500, 300), false}, GuideLine{QPointF(200, 302), QPointF(500, 308), false}},
                 std::pair{GuideLine{QPointF(60, 60), QPointF(60, 160), true}, GuideLine{QPointF(70, 60), QPointF(71.75, 160), true}},
                 std::pair{GuideLine{QPointF(40, 300), QPointF(100, 300), false}, GuideLine{QPointF(40, 309), QPointF(100, 310.05), false}}}) {
            const PhotoWarp wobble = solveGuides({first, second}, QSizeF(size), {}, {true, true, true}, &able);
            QVERIFY2(!able.vertical && !able.horizontal && wobble.vertical == 0 && wobble.horizontal == 0 &&
                         qAbs(wobble.straighten) < 45,
                     qPrintable(QString("%1/%2/%3").arg(wobble.straighten).arg(wobble.vertical).arg(wobble.horizontal)));
        }
        // A real camera tilted up at a building, not the tilt the solver models: its verticals come
        // out upright within a tenth of a degree.
        for (const double pitch : {5.0, 12.0, 20.0}) {
            const double f = 1.11 * 0.5 * std::hypot(size.width(), size.height()), t = qDegreesToRadians(pitch);
            const auto project = [&](double x, double y, double z) {
                // The camera turned up by pitch (y runs down): the building's top recedes.
                const double cy = std::cos(t) * y + std::sin(t) * z, cz = -std::sin(t) * y + std::cos(t) * z;
                return QPointF(size.width() / 2.0 + f * x / cz, size.height() / 2.0 + f * cy / cz);
            };
            const QList<GuideLine> edges{{project(-300, -500, 1200), project(-300, -50, 1200), true},
                                         {project(280, -500, 1200), project(280, -50, 1200), true}};
            // Its sides lean in toward the top, so the top widens.
            QVERIFY(edges[1].from.x() - edges[0].from.x() < edges[1].to.x() - edges[0].to.x());
            const PhotoWarp camera = solveGuides(edges, QSizeF(size), {}, {true, true, false});
            QVERIFY(camera.vertical > 0);
            for (const auto &line : edges) {
                const QPointF a = warpPoint(line.from, QSizeF(size), camera), b = warpPoint(line.to, QSizeF(size), camera);
                QVERIFY2(qAbs(qRadiansToDegrees(std::atan2(b.x() - a.x(), b.y() - a.y()))) < 0.1,
                         qPrintable(QString("pitch %1: %2/%3").arg(pitch).arg(camera.straighten).arg(camera.vertical)));
            }
        }
        // Nothing to solve, or no lines: as given.
        QCOMPARE(solveGuides({}, QSizeF(size), {5, 6, 7}, {true, true, true}), PhotoWarp(5, 6, 7));
        QCOMPARE(solveGuides(level, QSizeF(size), {5, 6, 7}, {false, false, false}), PhotoWarp(5, 6, 7));
    }

    // Acceptance (issue #17 criteria 1 and 2): the tilted architecture fixture, corrected from its
    // guide lines, stands upright in the export, and its landmarks are where the preview shows them.
    void correctsTheArchitectureFixture() {
        const QSize size(600, 450);
        const auto fixture = architectureFixture(size, {-37, 42, 18});
        const PhotoWarp solved = solveGuides(fixture.guides, QSizeF(size), {}, {true, true, true});
        Adjustments edits;
        edits.straighten = solved.straighten;
        edits.perspectiveVertical = solved.vertical;
        edits.perspectiveHorizontal = solved.horizontal;
        edits.crop = constrainCrop({}, size, solved);
        QVERIFY(!edits.crop.isEmpty());
        const QImage exported = developPhoto(fixture.photo, edits);
        QList<QPointF> found;
        for (int i = 0; i < 4; ++i) {
            const QPointF at = colorCentroid(exported, fixture.colors[i]);
            const QPointF expected = warpPoint(fixture.photoCorners[i], QSizeF(size), solved) - QPointF(edits.crop.topLeft());
            QVERIFY2(QLineF(at, expected).length() < 1.5,
                     qPrintable(QString("landmark %1 at %2,%3, expected %4,%5").arg(i).arg(at.x()).arg(at.y())
                                    .arg(expected.x()).arg(expected.y())));
            found << at;
        }
        // Upright and level: the facade's sides share an x, its top and bottom a y.
        QVERIFY2(qAbs(found[0].x() - found[2].x()) < 1.5 && qAbs(found[1].x() - found[3].x()) < 1.5,
                 qPrintable(QString("%1 %2 %3 %4").arg(found[0].x()).arg(found[2].x()).arg(found[1].x()).arg(found[3].x())));
        QVERIFY(qAbs(found[0].y() - found[1].y()) < 1.5 && qAbs(found[2].y() - found[3].y()) < 1.5);
        // Uncorrected they weren't.
        QVERIFY(qAbs(fixture.photoCorners[0].x() - fixture.photoCorners[2].x()) > 10);
        // The preview, made from a smaller original, shows them in the same places.
        const QImage small = fixture.photo.scaled(size / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage preview = applyEffects(cropPhoto(developBasePhoto(small, edits), edits.crop, size), edits);
        for (int i = 0; i < 4; ++i) {
            const QPointF at = colorCentroid(preview, fixture.colors[i]);
            const QPointF back(at.x() * edits.crop.width() / preview.width(), at.y() * edits.crop.height() / preview.height());
            QVERIFY2(QLineF(back, found[i]).length() < 3,
                     qPrintable(QString("preview landmark %1 at %2,%3, export %4,%5").arg(i).arg(back.x()).arg(back.y())
                                    .arg(found[i].x()).arg(found[i].y())));
        }
    }

    // Upright (issue #241): how far a line is from upright, or level, once warped, in degrees.
    static double leanAfter(const GuideLine &line, QSizeF canvas, PhotoWarp warp) {
        const QPointF a = warpPoint(line.from, canvas, warp), b = warpPoint(line.to, canvas, warp);
        const double dx = std::abs(b.x() - a.x()), dy = std::abs(b.y() - a.y());
        return qRadiansToDegrees(line.upright ? std::atan2(dx, dy) : std::atan2(dy, dx));
    }
    static QString warpText(PhotoWarp warp) {
        return QString("%1/%2/%3").arg(warp.straighten).arg(warp.vertical).arg(warp.horizontal);
    }

    // Line detection finds the tilted facade's edges, as straight lines along them, of the right kind.
    void uprightFindsTheFacadesEdges() {
        const QSize size(900, 600);
        const auto fixture = architectureFixture(size, {-37, 42, 18});
        const QList<GuideLine> found = upright::findLines(fixture.photo);
        QVERIFY(!found.isEmpty());
        double longest = 0;
        for (const auto &line : found) {
            QVERIFY(line.weight > 0 && line.weight <= 1);
            longest = std::max(longest, line.weight);
        }
        QCOMPARE(longest, 1.0);
        // Each edge of the facade has a found line of its kind along it: within 0.5 degrees of its
        // direction, its middle within 3 pixels of the edge, and at least half the edge's length.
        for (const auto &edge : fixture.guides) {
            const QLineF truth(edge.from, edge.to);
            bool along = false;
            for (const auto &line : found) {
                const QLineF candidate(line.from, line.to);
                const double angle = std::fmod(std::abs(candidate.angleTo(truth)), 180.0);
                const QPointF middle = (line.from + line.to) / 2;
                const double off = std::abs(truth.dy() * (middle.x() - truth.x1()) - truth.dx() * (middle.y() - truth.y1())) /
                                   truth.length();
                along = along || (line.upright == edge.upright && std::min(angle, 180 - angle) < 0.5 && off < 3 &&
                                  candidate.length() > 0.5 * truth.length());
            }
            QVERIFY2(along, qPrintable(QString("no line along %1,%2 %3,%4").arg(edge.from.x()).arg(edge.from.y())
                                           .arg(edge.to.x()).arg(edge.to.y())));
        }
    }

    // Acceptance (issue #241, first criterion): each mode brings the tilted facade's edges upright
    // and level within its stated tolerance, setting only the axes the mode corrects. Level: the
    // level edges within 0.25 degrees, both perspectives 0. Vertical: the upright and level edges
    // within 0.5 degrees, Horizontal 0. Full and Auto: every edge within 0.5 degrees. (Found here
    // at most 0.12 degrees; the margin is for other OpenCV versions.) Auto stops a tilt at its
    // limit (50); Full goes further, its every edge within 0.5 degrees of a tilt of 85. The
    // fixtures are found at 900 x 600 and, scaled down for the search, at 1500 x 1000.
    void uprightModesCorrectTheArchitectureFixture() {
        struct Case {
            upright::Mode mode;
            PhotoWarp correction;
            double tolerance;
        };
        const QList<Case> cases{
            {upright::Mode::Level, {32, 0, 0}, 0.25},    {upright::Mode::Level, {-55, 25, 0}, 0.25},
            {upright::Mode::Vertical, {23, 35, 0}, 0.5}, {upright::Mode::Vertical, {-40, -30, 0}, 0.5},
            {upright::Mode::Full, {-37, 42, 18}, 0.5},   {upright::Mode::Full, {23, 35, -12}, 0.5},
            {upright::Mode::Auto, {-37, 42, 18}, 0.5},   {upright::Mode::Auto, {23, 35, -12}, 0.5},
            {upright::Mode::Auto, {15, 0, 0}, 0.5}};
        for (const QSize size : {QSize(900, 600), QSize(1500, 1000)}) {
            for (const auto &c : cases) {
                const auto fixture = architectureFixture(size, c.correction);
                const auto solved = upright::solve(fixture.photo, c.mode);
                QVERIFY(solved);
                const QString what = QString("mode %1, %2x%3, fixture %4, solved %5")
                                         .arg(int(c.mode)).arg(size.width()).arg(size.height())
                                         .arg(warpText(c.correction), warpText(*solved));
                for (const auto &edge : fixture.guides) {
                    // Level corrects the level edges only; the rest, every edge.
                    if (c.mode == upright::Mode::Level && edge.upright)
                        continue;
                    const double lean = leanAfter(edge, QSizeF(size), *solved);
                    QVERIFY2(lean <= c.tolerance, qPrintable(QString("%1: an edge %2 degrees off").arg(what).arg(lean)));
                }
                if (c.mode == upright::Mode::Level)
                    QVERIFY2(solved->vertical == 0 && solved->horizontal == 0, qPrintable(what));
                if (c.mode == upright::Mode::Vertical)
                    QVERIFY2(solved->horizontal == 0, qPrintable(what));
                // Uncorrected, the fixture's edges were further off than the tolerance.
                double before = 0;
                for (const auto &edge : fixture.guides)
                    before = std::max(before, leanAfter(edge, QSizeF(size), {}));
                QVERIFY2(before > 2 * c.tolerance, qPrintable(what));
            }
        }
        // A strong tilt: Full corrects it all; Auto stops the vertical at its limit, levels the
        // facade, and leans its sides in less than before.
        const QSize size(900, 600);
        const auto strong = architectureFixture(size, {18, 85, 0});
        const auto full = upright::solve(strong.photo, upright::Mode::Full);
        const auto balanced = upright::solve(strong.photo, upright::Mode::Auto);
        QVERIFY(full && balanced);
        QVERIFY2(qAbs(full->vertical - 85) <= 2, qPrintable(warpText(*full)));
        for (const auto &edge : strong.guides)
            QVERIFY2(leanAfter(edge, QSizeF(size), *full) <= 0.5,
                     qPrintable(QString("%1: %2").arg(warpText(*full)).arg(leanAfter(edge, QSizeF(size), *full))));
        QVERIFY2(balanced->vertical == upright::autoPerspectiveLimit && qAbs(balanced->horizontal) <= 2,
                 qPrintable(warpText(*balanced)));
        for (const auto &edge : strong.guides) {
            const double lean = leanAfter(edge, QSizeF(size), *balanced);
            if (edge.upright)
                QVERIFY2(lean < 0.5 * leanAfter(edge, QSizeF(size), {}), qPrintable(warpText(*balanced)));
            else
                QVERIFY2(lean <= 0.5, qPrintable(QString("%1: %2").arg(warpText(*balanced)).arg(lean)));
        }
    }

    // Acceptance (issue #241, second criterion): no usable lines, no correction from any mode; and
    // the same pixels always give the same values.
    void uprightFindsNoLinesInAPhotoWithout() {
        const QSize size(900, 600);
        QImage flat(size, QImage::Format_RGB32);
        flat.fill(QColor(120, 140, 160));
        QImage gradient(size, QImage::Format_RGB32);
        QImage noise(size, QImage::Format_RGB32);
        QRandomGenerator random(241);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int v = 30 + 190 * (x + y) / (size.width() + size.height());
                gradient.setPixel(x, y, qRgb(v, v / 2 + 40, 220 - v / 2));
                const int n = random.bounded(256);
                noise.setPixel(x, y, qRgb(n, random.bounded(256), random.bounded(256)));
            }
        // Round shapes (balls, say): edges, but curved all along.
        QImage blob = gradient.copy();
        {
            QPainter painter(&blob);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(240, 230, 200));
            painter.drawEllipse(QPointF(250, 300), 80, 80);
            painter.setBrush(QColor(200, 40, 30));
            painter.drawEllipse(QPointF(620, 260), 60, 60);
        }
        for (const auto &[name, photo] : {std::pair{"flat", flat}, std::pair{"gradient", gradient},
                                          std::pair{"noise", noise}, std::pair{"blob", blob}}) {
            QVERIFY2(upright::findLines(photo).isEmpty(), name);
            for (const auto mode : {upright::Mode::Auto, upright::Mode::Level, upright::Mode::Vertical, upright::Mode::Full})
                QVERIFY2(!upright::solve(photo, mode), qPrintable(QString("%1, mode %2").arg(name).arg(int(mode))));
        }
        QVERIFY(!upright::solve(QImage(), upright::Mode::Auto));
        // One level line (a horizon): Level and Auto straighten from it; Vertical and Full, which need
        // two upright lines apart, have no usable lines.
        QImage horizon(size, QImage::Format_RGB32);
        horizon.fill(QColor(150, 190, 230));
        {
            QPainter painter(&horizon);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(60, 80, 60));
            QTransform turn;
            turn.translate(450, 300);
            turn.rotate(-2.5);
            turn.translate(-450, -300);
            painter.drawPolygon(turn.map(QPolygonF(QRectF(-200, 330, 1300, 600))));
        }
        const auto level = upright::solve(horizon, upright::Mode::Level);

        QVERIFY(level);
        QVERIFY2(qAbs(level->straighten - 25) <= 1 && level->vertical == 0 && level->horizontal == 0,
                 qPrintable(warpText(*level)));
        QCOMPARE(*upright::solve(horizon, upright::Mode::Auto), *level);
        QVERIFY(!upright::solve(horizon, upright::Mode::Vertical));
        QVERIFY(!upright::solve(horizon, upright::Mode::Full));
        // The same pixels, in another image, in either order of modes, give the same values.
        const auto fixture = architectureFixture(size, {-37, 42, 18});
        QList<PhotoWarp> first;
        for (const auto mode : {upright::Mode::Auto, upright::Mode::Level, upright::Mode::Vertical, upright::Mode::Full})
            first << *upright::solve(fixture.photo, mode);
        const QImage copy = fixture.photo.copy();
        QVERIFY(copy.constBits() != fixture.photo.constBits());
        for (const int i : {3, 1, 0, 2, 3, 1})
            QCOMPARE(*upright::solve(copy, upright::Mode(i)), first[i]);
        QCOMPARE(upright::findLines(copy).size(), upright::findLines(fixture.photo).size());
    }

    // A lens's curved lines are corrected (issue #18) before lines are found. A facade drawn through
    // a profile's lens (the Sony E 10-18mm at 10 mm) is measured corrected by the profile and comes
    // out upright and level within 0.5 degrees; so does one drawn with strong barrel distortion,
    // corrected by the manual Distortion in the same pass, whose horizon is found whole only then.
    void uprightCorrectsTheLensBeforeFindingLines() {
        QVERIFY2(lensprofile::databaseLoaded(), "These tests need the lensfun package's database");
        const QSize size(1200, 800);
        const PhotoWarp correction{-30, 38, 12};
        const auto fixture = architectureFixture(size, correction);
        const auto worst = [&](PhotoWarp warp, double scale) {
            // Corrected, the scene is enlarged about the center by the correction's scale.
            const QPointF center(size.width() / 2.0, size.height() / 2.0);
            const auto inCorrected = [&](QPointF p) { return center + (p - center) / scale; };
            double lean = 0;
            for (const auto &edge : fixture.guides)
                lean = std::max(lean, leanAfter({inCorrected(edge.from), inCorrected(edge.to), edge.upright}, QSizeF(size), warp));
            return lean;
        };

        // Through the profile: the fixture as the lens draws it (see lensDrawnGrid).
        const auto choice = lensprofile::match("Sony", "ILCE-6000", "E 10-18mm f/4 OSS", 10, 4.0).choice;
        QVERIFY(choice.valid());
        lfDatabase db;
        QCOMPARE(db.Load(), LF_NO_ERROR);
        const lfLens *lens = nullptr;
        for (const lfLens *const *l = db.GetLenses(); l && *l && !lens; ++l)
            if (QByteArray((*l)->Model) == choice.model.toUtf8() && std::abs((*l)->CropFactor - choice.cropFactor) < 0.001)
                lens = *l;
        QVERIFY(lens);
        lfModifier modifier(lens, float(choice.cameraCropFactor), size.width(), size.height());
        modifier.Initialize(lens, LF_PF_F32, float(choice.focalLength), float(choice.aperture), 1000, 1, lens->Type,
                            LF_MODIFY_DISTORTION, true);
        QImage drawn(size, QImage::Format_RGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                float scene[2];
                modifier.ApplyGeometryDistortion(x, y, 1, 1, scene);
                drawn.setPixel(x, y, fixture.photo.pixel(std::clamp(qRound(scene[0]), 0, size.width() - 1),
                                                         std::clamp(qRound(scene[1]), 0, size.height() - 1)));
            }
        Adjustments profiled;
        profiled.lensProfile = choice;
        const lens::Geometry geometry(profiled, size);
        QVERIFY(geometry.hasProfile() && geometry.movesPixels());
        // What Upright measures is the photo corrected.
        QImage corrected = drawn.convertToFormat(QImage::Format_ARGB32);
        lens::apply(corrected, profiled);
        QCOMPARE(upright::measuredPhoto(drawn, profiled), corrected);
        const auto solved = upright::solve(upright::measuredPhoto(drawn, profiled), upright::Mode::Full);
        QVERIFY(solved);
        QVERIFY2(worst(*solved, geometry.scale()) <= 0.5,
                 qPrintable(QString("%1: %2").arg(warpText(*solved)).arg(worst(*solved, geometry.scale()))));

        // Strong barrel distortion: each pixel shows the scene point the manual correction moves
        // there, so corrected, the photo is the scene again, at its own scale.
        Adjustments barrel;
        barrel.values[Adjustments::LensDistortion] = 100;
        const lens::Mapping mapping = lens::mappingOf(barrel);
        QCOMPARE(mapping.scale, 1.0);
        const double half = 0.5 * std::hypot(size.width(), size.height());
        QImage bowed(size, QImage::Format_RGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double dx = x + 0.5 - size.width() / 2.0, dy = y + 0.5 - size.height() / 2.0;
                const double rho = std::hypot(dx, dy) / half;
                double r = rho;
                for (int i = 0; i < 30; ++i)
                    r -= (mapping.sourceRadius(r, 1) - rho) / (1 - 3 * mapping.distortion * r * r);
                const double k = rho > 0 ? r / rho : 1;
                bowed.setPixel(x, y, fixture.photo.pixel(std::clamp(int(size.width() / 2.0 + dx * k), 0, size.width() - 1),
                                                         std::clamp(int(size.height() / 2.0 + dy * k), 0, size.height() - 1)));
            }
        const QImage measured = upright::measuredPhoto(bowed, barrel);
        const auto straightened = upright::solve(measured, upright::Mode::Full);
        QVERIFY(straightened);
        QVERIFY2(worst(*straightened, 1) <= 0.5,
                 qPrintable(QString("%1: %2").arg(warpText(*straightened)).arg(worst(*straightened, 1))));
        // The horizon, across the whole photo, is one straight line once corrected; bowed, it breaks
        // into pieces under half the width.
        const auto longestLevel = [](const QImage &photo) {
            double longest = 0;
            for (const auto &line : upright::findLines(photo))
                if (!line.upright)
                    longest = std::max(longest, QLineF(line.from, line.to).length());
            return longest;
        };
        QVERIFY2(longestLevel(measured) > 0.95 * size.width(), qPrintable(QString::number(longestLevel(measured))));
        QVERIFY2(longestLevel(bowed) < 0.5 * size.width(), qPrintable(QString::number(longestLevel(bowed))));
    }

    // Acceptance (issue #241, third criterion; issue #17's second): after an automatic correction the
    // facade's landmarks are where the preview shows them, within 1.5 pixels in the export and 3
    // pixels in a preview made from an original half the size.
    void uprightKeepsThePreviewAndExportAligned() {
        const QSize size(600, 450);
        const auto fixture = architectureFixture(size, {-37, 42, 18});
        for (const auto mode : {upright::Mode::Auto, upright::Mode::Full}) {
            const auto solved = upright::solve(fixture.photo, mode);
            QVERIFY(solved);
            Adjustments edits;
            edits.straighten = solved->straighten;
            edits.perspectiveVertical = solved->vertical;
            edits.perspectiveHorizontal = solved->horizontal;
            edits.crop = constrainCrop({}, size, *solved);
            QVERIFY(!edits.crop.isEmpty());
            const QImage exported = developPhoto(fixture.photo, edits);
            const QImage small = fixture.photo.scaled(size / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            const QImage preview = applyEffects(cropPhoto(developBasePhoto(small, edits), edits.crop, size), edits);
            QList<QPointF> found;
            for (int i = 0; i < 4; ++i) {
                const QPointF at = colorCentroid(exported, fixture.colors[i]);
                const QPointF expected = warpPoint(fixture.photoCorners[i], QSizeF(size), *solved) - QPointF(edits.crop.topLeft());
                QVERIFY2(QLineF(at, expected).length() < 1.5,
                         qPrintable(QString("landmark %1 at %2,%3, expected %4,%5").arg(i).arg(at.x()).arg(at.y())
                                        .arg(expected.x()).arg(expected.y())));
                const QPointF shown = colorCentroid(preview, fixture.colors[i]);
                const QPointF back(shown.x() * edits.crop.width() / preview.width(),
                                   shown.y() * edits.crop.height() / preview.height());
                QVERIFY2(QLineF(back, at).length() < 3,
                         qPrintable(QString("preview landmark %1 at %2,%3, export %4,%5").arg(i).arg(back.x())
                                        .arg(back.y()).arg(at.x()).arg(at.y())));
                found << at;
            }
            // Upright and level in the export: the facade's sides share an x, its top and bottom a y.
            QVERIFY(qAbs(found[0].x() - found[2].x()) < 2 && qAbs(found[1].x() - found[3].x()) < 2);
            QVERIFY(qAbs(found[0].y() - found[1].y()) < 2 && qAbs(found[2].y() - found[3].y()) < 2);
        }
    }

    // The crop a straightened photo keeps: inside it, as large as its center allows, stable, and the
    // same crop when already inside.
    // Review of PR #170: whatever it's given, the constraint returns a crop inside the photo, or no
    // crop when none fits, and returns that again: a recipe read twice reads the same.
    void constrainsEveryCropStably() {
        for (const QSize canvas : {QSize(1, 1), QSize(1, 500), QSize(500, 1), QSize(2, 2), QSize(3, 7), QSize(4000, 3)}) {
            for (const int angle : {1, 100, -450}) {
                const QRect crop = constrainCrop({}, canvas, angle);
                QVERIFY2(crop.isNull() || cropInsidePhoto(crop, canvas, angle),
                         qPrintable(QString("%1x%2 %3").arg(canvas.width()).arg(canvas.height()).arg(angle)));
                QVERIFY(QRect(QPoint(), canvas).contains(crop) || crop.isNull());
                QCOMPARE(constrainCrop(crop, canvas, angle), crop);
            }
        }
        QRandomGenerator random(170);
        for (int i = 0; i < 20000; ++i) {
            const QSize canvas(1 + random.bounded(3000), 1 + random.bounded(3000));
            const int x = random.bounded(canvas.width()), y = random.bounded(canvas.height());
            const QRect crop(x, y, 1 + random.bounded(canvas.width() - x), 1 + random.bounded(canvas.height() - y));
            const int angle = random.bounded(-450, 451);
            const QSize aspect = random.bounded(3) == 0 ? QSize(1 + random.bounded(16), 1 + random.bounded(16)) : QSize();
            const QRect once = constrainCrop(crop, canvas, angle, aspect);
            QVERIFY2(once.isNull() || cropInsidePhoto(once, canvas, angle),
                     qPrintable(QString("%1x%2 %3").arg(canvas.width()).arg(canvas.height()).arg(angle)));
            QCOMPARE(constrainCrop(once, canvas, angle, aspect), once);
        }
    }

    void constrainsTheCropInsideTheStraightenedPhoto() {
        const QSize canvas(600, 400);
        QCOMPARE(constrainCrop(QRect(10, 10, 50, 50), canvas, 0), QRect(10, 10, 50, 50));
        QVERIFY(constrainCrop({}, canvas, 0).isNull());
        for (const int angle : {1, 25, -100, 333, 450, -450}) {
            const QRect whole = constrainCrop({}, canvas, angle);
            QVERIFY(cropInsidePhoto(whole, canvas, angle));
            // Centered, of the canvas's aspect within rounding, and maximal: a pixel more all round
            // leaves the photo.
            QVERIFY(qAbs(whole.center().x() - 299.5) <= 1 && qAbs(whole.center().y() - 199.5) <= 1);
            QVERIFY(qAbs(double(whole.width()) / whole.height() - 1.5) < 0.02);
            QVERIFY(!cropInsidePhoto(whole.adjusted(-2, -2, 2, 2), canvas, angle));
            QCOMPARE(constrainCrop(whole, canvas, angle), whole);
            for (const QRect crop : {QRect(0, 0, 600, 400), QRect(0, 0, 100, 100), QRect(500, 300, 100, 100),
                                     QRect(250, 150, 100, 100), QRect(1, 1, 3, 3), QRect(0, 180, 600, 40)}) {
                const QRect kept = constrainCrop(crop, canvas, angle);
                QVERIFY2(cropInsidePhoto(kept, canvas, angle),
                         qPrintable(QString("%1: %2,%3 %4x%5").arg(angle).arg(kept.x()).arg(kept.y()).arg(kept.width()).arg(kept.height())));
                QCOMPARE(constrainCrop(kept, canvas, angle), kept);
            }
            // A locked aspect holds.
            const QRect square = constrainCrop(QRect(0, 0, 600, 400), canvas, angle, QSize(1, 1));
            QVERIFY(cropInsidePhoto(square, canvas, angle));
            QVERIFY(qAbs(square.width() - square.height()) <= 1);
        }
        // A crop already inside is kept as it is.
        QCOMPARE(constrainCrop(QRect(250, 150, 100, 100), canvas, 50), QRect(250, 150, 100, 100));
    }

    // Preview and export line up (issue #17 acceptance): a landmark lands where the transform puts
    // it, at full size and at a preview's scale, through a turn, a flip, a straighten, and a crop.
    void landmarksLineUpAtEveryScale() {
        QImage photo(600, 400, QImage::Format_RGB32);
        photo.fill(Qt::black);
        const QPointF landmark(421, 131);
        for (int y = -3; y <= 3; ++y)
            for (int x = -3; x <= 3; ++x)
                photo.setPixelColor(int(landmark.x()) + x, int(landmark.y()) + y, Qt::white);
        const auto centroid = [](const QImage &image) {
            double sx = 0, sy = 0, total = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const double v = qGray(image.pixel(x, y));
                    if (v > 64) {
                        sx += (x + 0.5) * v;
                        sy += (y + 0.5) * v;
                        total += v;
                    }
                }
            return total ? QPointF(sx / total, sy / total) : QPointF(-1, -1);
        };
        int checked = 0;
        for (const int rotation : {0, 1, 3}) {
            for (const int angle : {0, 77, -210}) {
                for (const bool flip : {false, true}) {
                  for (const int tilt : {0, 55}) {
                    Adjustments edits;
                    edits.rotation = rotation;
                    edits.straighten = angle;
                    edits.flipHorizontal = flip;
                    // Perspective too (slice 3).
                    edits.perspectiveVertical = tilt;
                    edits.perspectiveHorizontal = -tilt / 2;
                    const QSize canvas = rotatedSize(photo.size(), rotation);
                    edits.crop = constrainCrop(QRect(QPoint(), canvas).adjusted(20, 30, -10, -5), canvas, warpOf(edits));
                    // Where it should be: the landmark's center turned, flipped and straightened, then cropped.
                    const QTransform turn = QImage::trueMatrix(QTransform().rotate(90 * rotation), photo.width(), photo.height());
                    const QPointF expected = geometryTransform(QSizeF(canvas), edits).map(turn.map(landmark + QPointF(0.5, 0.5)))
                                             - QPointF(edits.crop.topLeft());
                    // A strong tilt can move it out of the crop.
                    if (!QRectF(QPointF(6, 6), QSizeF(edits.crop.size()) - QSizeF(12, 12)).contains(expected))
                        continue;
                    ++checked;
                    const QPointF full = centroid(developPhoto(photo, edits));
                    QVERIFY2(QLineF(full, expected).length() < 1.0,
                             qPrintable(QString("full %1,%2 expected %3,%4 (rotation %5, angle %6, flip %7)")
                                            .arg(full.x()).arg(full.y()).arg(expected.x()).arg(expected.y())
                                            .arg(rotation).arg(angle).arg(flip)));
                    // At a quarter's scale, as the editor's preview is made from a smaller original.
                    const QImage small = photo.scaled(photo.size() / 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                    const QImage preview = applyEffects(cropPhoto(developBasePhoto(small, edits), edits.crop, canvas), edits);
                    const QPointF scaled = centroid(preview);
                    const QSizeF shown = edits.crop.size();
                    const QPointF back(scaled.x() * shown.width() / preview.width(), scaled.y() * shown.height() / preview.height());
                    QVERIFY2(QLineF(back, expected).length() < 4.0,
                             qPrintable(QString("preview %1,%2 expected %3,%4 (rotation %5, angle %6, flip %7)")
                                            .arg(back.x()).arg(back.y()).arg(expected.x()).arg(expected.y())
                                            .arg(rotation).arg(angle).arg(flip)));
                  }
                }
            }
        }
        QVERIFY2(checked >= 30, qPrintable(QString::number(checked)));
    }

    // Issue #17 review: whole pixels only come near a ratio, so a fitted crop must be fitted already,
    // or each pass (history, reopening Crop, a same-size paste) would shave a pixel.
    void fittingACropTwiceChangesNothing() {
        const QList<QSize> aspects{{16, 9}, {9, 16}, {5, 7}, {7, 4}, {3, 2}, {1, 1}, {999, 1}, {1, 999}, {6000, 4001}};
        for (const QSize aspect : aspects) {
            for (int width = 1; width <= 400; width += 3) {
                for (int height = 1; height <= 400; height += 7) {
                    const QSize bounds(410, 410);
                    const QRect crop(5, 5, width, height);
                    const QRect once = editfields::fitAspect(crop, aspect, bounds);
                    QVERIFY(crop.contains(once));
                    const QRect twice = editfields::fitAspect(once, aspect, bounds);
                    QVERIFY2(twice == once, qPrintable(QString("%1:%2 %3x%4 -> %5x%6 -> %7x%8")
                                                           .arg(aspect.width()).arg(aspect.height()).arg(width).arg(height)
                                                           .arg(once.width()).arg(once.height()).arg(twice.width()).arg(twice.height())));
                }
            }
        }
        // The reviewer's case: 205×116 at 16:9 is 206×116 rounded, so it is fitted to 205×115 once.
        QCOMPARE(editfields::fitAspect(QRect(0, 0, 205, 116), QSize(16, 9), QSize(300, 300)).size(), QSize(205, 115));
        QCOMPARE(editfields::fitAspect(QRect(0, 0, 205, 115), QSize(16, 9), QSize(300, 300)).size(), QSize(205, 115));
        // Review 2: no int overflow at extreme ratios; a tall crop at 100000:1 is a 1-pixel strip.
        QCOMPARE(editfields::fitAspect(QRect(0, 0, 32704, 42950), QSize(100000, 1), QSize(40000, 50000)).size(), QSize(32704, 1));
        QCOMPARE(editfields::fitAspect(QRect(0, 0, 42950, 32704), QSize(1, 100000), QSize(50000, 40000)).size(), QSize(1, 32704));
        // Cut to bounds first; no aspect leaves the crop alone.
        QCOMPARE(editfields::fitAspect(QRect(-10, 0, 120, 100), QSize(1, 1), QSize(100, 100)), QRect(0, 0, 100, 100));
        QCOMPARE(editfields::fitAspect(QRect(3, 4, 50, 20), QSize(), QSize(100, 100)), QRect(3, 4, 50, 20));
    }

    void pastesOnlyTheChosenFields() {
        Adjustments source;
        source.values[Adjustments::Exposure] = 50;
        source.values[Adjustments::Contrast] = 20;
        source.values[Adjustments::Saturation] = -30;
        source.values[Adjustments::ShadowHue] = 200;
        source.values[Adjustments::ShadowSaturation] = 40;
        source.values[Adjustments::Grain] = 30;
        source.curves[0] = {{0, 0}, {128, 160}, {255, 255}};
        source.sampledColors = {{29, 79, 84, 10, 0, -100, 0}};
        source.crop = QRect(100, 50, 200, 100);  // Of a 400×200 photo: the right half, middle.
        const QSize sourceSize(400, 200);
        Adjustments target;
        target.values[Adjustments::Exposure] = -20;
        target.values[Adjustments::Saturation] = 15;
        target.values[Adjustments::Grain] = 5;
        target.crop = QRect(10, 20, 300, 400);
        const QSize targetSize(600, 900);

        // Nothing chosen changes nothing.
        QVERIFY(editfields::apply(target, targetSize, source, sourceSize, {}) == target);

        const auto pasted = editfields::apply(target, targetSize, source, sourceSize,
                                              editfields::fieldsOf({"tone", "colorGrading"}));
        QCOMPARE(pasted.values[Adjustments::Exposure], 50);
        QCOMPARE(pasted.values[Adjustments::Contrast], 20);
        QCOMPARE(pasted.values[Adjustments::ShadowHue], 200);
        QCOMPARE(pasted.values[Adjustments::ShadowSaturation], 40);
        // What wasn't chosen is the target's own.
        QCOMPARE(pasted.values[Adjustments::Saturation], 15);
        QCOMPARE(pasted.values[Adjustments::Grain], 5);
        QVERIFY(pasted.curves == target.curves);
        QVERIFY(pasted.sampledColors.empty());
        QCOMPARE(pasted.crop, target.crop);
        // A target turned its own way keeps its rotation, and its crop when Crop isn't chosen.
        Adjustments turnedSource = source;
        turnedSource.rotation = 3;
        turnedSource.crop = QRect(50, 100, 100, 200);  // The middle quarter of its turned 200×400 frame.
        Adjustments turnedTarget = target;
        turnedTarget.rotation = 1;
        turnedTarget.crop = QRect(30, 40, 500, 200);  // Of its turned 900×600 frame.
        const auto toneOnly = editfields::apply(turnedTarget, targetSize, turnedSource, sourceSize, editfields::fieldsOf({"tone"}));
        QCOMPARE(toneOnly.rotation, 1);
        QCOMPARE(toneOnly.crop, turnedTarget.crop);
        // Crop chosen: the middle quarter of the target's own turned frame.
        const auto cropOnly = editfields::apply(turnedTarget, targetSize, turnedSource, sourceSize, editfields::fieldsOf({"crop"}));
        QCOMPARE(cropOnly.rotation, 1);
        QCOMPARE(cropOnly.crop, QRect(225, 150, 450, 300));
        // Rotation and Crop both chosen, onto the unturned 600×900 target: the fractions are of the frame
        // after the new rotation, 900×600.
        const auto both = editfields::apply(target, targetSize, turnedSource, sourceSize, editfields::fieldsOf({"rotation", "crop"}));
        QCOMPARE(both.rotation, 3);
        QCOMPARE(both.crop, QRect(225, 150, 450, 300));
        for (int c = 0; c < Adjustments::Count; ++c) {
            const auto key = QLatin1String(adjustmentTable[c].key);
            const bool chosen = editfields::fieldsOf({"tone", "colorGrading"}).contains(key);
            QCOMPARE(pasted.values[c], (chosen ? source : target).values[c]);
        }

        // Every group together is the whole recipe, with the crop as fractions: the right half, middle.
        QStringList everything;
        for (const auto &group : editfields::groups())
            everything << QLatin1String(group.key);
        const auto whole = editfields::apply(target, targetSize, source, sourceSize, editfields::fieldsOf(everything));
        QVERIFY(whole.curves == source.curves && whole.sampledColors == source.sampledColors);
        QCOMPARE(whole.crop, QRect(150, 225, 300, 450));
        // A crop of the same fractions on a photo of the same size is the same crop.
        QCOMPARE(editfields::apply({}, sourceSize, source, sourceSize, editfields::fieldsOf({"crop"})).crop, source.crop);
        // No crop pastes as no crop.
        QVERIFY(editfields::apply(target, targetSize, Adjustments{}, sourceSize, editfields::fieldsOf({"crop"})).crop.isEmpty());

        // Issue #17: the Crop group carries the locked aspect. Onto a photo of another shape the
        // fractions would stretch it, so the crop keeps the aspect instead, centered where it lands.
        Adjustments square = source;
        square.crop = QRect(100, 0, 200, 200);  // A centered square of the 400×200 photo.
        square.cropAspect = QSize(1, 1);
        const auto squared = editfields::apply(target, targetSize, square, sourceSize, editfields::fieldsOf({"crop"}));
        QCOMPARE(squared.cropAspect, QSize(1, 1));
        QCOMPARE(squared.crop.width(), squared.crop.height());
        QVERIFY(QRect(0, 0, 600, 900).contains(squared.crop));
        QCOMPARE(squared.crop, QRect(150, 300, 300, 300));
        // Other groups leave the target's aspect alone; no aspect pastes as free.
        Adjustments lockedTarget = target;
        lockedTarget.cropAspect = QSize(3, 4);
        QCOMPARE(editfields::apply(lockedTarget, targetSize, square, sourceSize, editfields::fieldsOf({"tone"})).cropAspect,
                 QSize(3, 4));
        QVERIFY(editfields::apply(lockedTarget, targetSize, source, sourceSize, editfields::fieldsOf({"crop"})).cropAspect.isEmpty());
        // A rotation without the crop turns the target's aspect with its crop.
        Adjustments turnedSquare = square;
        turnedSquare.rotation = 1;
        lockedTarget.crop = QRect(0, 0, 300, 400);
        const auto rotatedOnly = editfields::apply(lockedTarget, targetSize, turnedSquare, sourceSize, editfields::fieldsOf({"rotation"}));
        QCOMPARE(rotatedOnly.cropAspect, QSize(4, 3));
        QCOMPARE(rotatedOnly.crop.size(), QSize(400, 300));
        // A lock without a crop turns with a pasted rotation, as Rotate turns it.
        Adjustments original;
        original.cropAspect = QSize(3, 2);
        const auto turnedLock = editfields::apply(original, QSize(300, 200), turnedSquare, sourceSize, editfields::fieldsOf({"rotation"}));
        QCOMPARE(turnedLock.rotation, 1);
        QCOMPARE(turnedLock.cropAspect, QSize(2, 3));
        QVERIFY(turnedLock.crop.isNull());
        // A lock without a crop pasted onto a photo of another aspect crops it to the lock, centered;
        // onto one of the same aspect it stays no crop. (The source isn't square, so 1:1 isn't its
        // Original.)
        Adjustments lockOnly;
        lockOnly.cropAspect = QSize(1, 1);
        QCOMPARE(editfields::apply(Adjustments{}, QSize(300, 200), lockOnly, QSize(80, 50), editfields::fieldsOf({"crop"})).crop,
                 QRect(50, 0, 200, 200));
        QVERIFY(editfields::apply(Adjustments{}, QSize(80, 80), lockOnly, QSize(80, 50), editfields::fieldsOf({"crop"})).crop.isNull());
        // Slice 2: Geometry is a group of its own. Pasted alone it keeps the target's crop,
        // shrunk inside the straightened photo; a rotation pasted without it turns the target's flips.
        Adjustments level;
        level.straighten = -120;
        level.flipHorizontal = true;
        Adjustments framed;
        framed.crop = QRect(0, 0, 300, 200);
        const auto leveled = editfields::apply(framed, QSize(300, 200), level, QSize(40, 40), editfields::fieldsOf({"geometry"}));
        QCOMPARE(leveled.straighten, -120);
        QVERIFY(leveled.flipHorizontal && !leveled.flipVertical);
        QVERIFY(cropInsidePhoto(leveled.crop, QSize(300, 200), -120));
        QVERIFY(editfields::apply(framed, QSize(300, 200), level, QSize(40, 40), editfields::fieldsOf({"tone"})) == framed);
        Adjustments mirrored;
        mirrored.flipHorizontal = true;
        const auto quarter = editfields::apply(mirrored, QSize(300, 200), turnedSquare, sourceSize, editfields::fieldsOf({"rotation"}));
        QVERIFY(!quarter.flipHorizontal && quarter.flipVertical);
        Adjustments turnedLevel = level;
        turnedLevel.rotation = 1;
        const auto together = editfields::apply(mirrored, QSize(300, 200), turnedLevel, QSize(40, 40),
                                                editfields::fieldsOf({"rotation", "geometry"}));
        QVERIFY(together.flipHorizontal && !together.flipVertical);
        QCOMPARE(together.straighten, -120);
        // Slice 3: perspective is in the group, and a rotation pasted without it turns the target's.
        Adjustments tilt;
        tilt.perspectiveVertical = 40;
        tilt.perspectiveHorizontal = -15;
        const auto tilted = editfields::apply(framed, QSize(300, 200), tilt, QSize(40, 40), editfields::fieldsOf({"geometry"}));
        QCOMPARE(tilted.perspectiveVertical, 40);
        QCOMPARE(tilted.perspectiveHorizontal, -15);
        QVERIFY(cropInsidePhoto(tilted.crop, QSize(300, 200), warpOf(tilted)));
        const auto tiltTurned = editfields::apply(tilt, QSize(300, 200), turnedSquare, sourceSize, editfields::fieldsOf({"rotation"}));
        QCOMPARE(std::pair(tiltTurned.perspectiveVertical, tiltTurned.perspectiveHorizontal), turnPerspective(40, -15, true));
        Adjustments tiltOnTurned = tilt;
        tiltOnTurned.rotation = 1;
        const auto tiltTogether = editfields::apply(Adjustments{}, QSize(300, 200), tiltOnTurned, QSize(40, 40),
                                                    editfields::fieldsOf({"rotation", "geometry"}));
        QCOMPARE(tiltTogether.perspectiveVertical, 40);
        // Review 2: Original (the source's own aspect, no crop) is each photo's own, so a portrait
        // keeps its whole frame with its own lock.
        Adjustments originalLock;
        originalLock.cropAspect = QSize(3, 2);
        const auto ontoPortrait = editfields::apply(Adjustments{}, QSize(200, 300), originalLock, QSize(300, 200),
                                                    editfields::fieldsOf({"crop"}));
        QVERIFY(ontoPortrait.crop.isNull());
        QCOMPARE(ontoPortrait.cropAspect, QSize(2, 3));
        // A changed aspect alone is a Crop change, so history names it.
        Adjustments relocked = lockedTarget;
        relocked.cropAspect = QSize(1, 1);
        QVERIFY(!(editfields::apply(lockedTarget, targetSize, relocked, targetSize, editfields::fieldsOf({"crop"})) == lockedTarget));
        QVERIFY(editfields::apply(lockedTarget, targetSize, relocked, targetSize, editfields::fieldsOf({"tone"})) == lockedTarget);

        // A rotation without the crop turns the target's own crop with the photo, as Rotate does:
        // a quarter turn clockwise of the 600×900 photo, then back, is where it started.
        Adjustments turned;
        turned.rotation = 1;
        const auto rotated = editfields::apply(target, targetSize, turned, sourceSize, editfields::fieldsOf({"rotation"}));
        QCOMPARE(rotated.rotation, 1);
        QCOMPARE(rotated.crop, QRect(900 - 20 - 400, 10, 400, 300));
        QCOMPARE(editfields::apply(rotated, targetSize, Adjustments{}, sourceSize, editfields::fieldsOf({"rotation"})).crop,
                 target.crop);
        // Half a turn, and three quarters, land where Rotate's steps would (three quarters as one to the left).
        turned.rotation = 2;
        QCOMPARE(editfields::apply(target, targetSize, turned, sourceSize, editfields::fieldsOf({"rotation"})).crop,
                 QRect(600 - 10 - 300, 900 - 20 - 400, 300, 400));
        turned.rotation = 3;
        QCOMPARE(editfields::apply(target, targetSize, turned, sourceSize, editfields::fieldsOf({"rotation"})).crop,
                 QRect(20, 600 - 10 - 300, 400, 300));
    }

    // Issue #14: color grading tints and lifts shadows, midtones, and highlights by the final luma,
    // keeping brightness, with Balance and Blending moving and widening the zones.
    void gradesShadowsMidtonesAndHighlights() {
        const auto developed = [](QRgb color, const Adjustments &edits) {
            QImage one(1, 1, QImage::Format_RGB32);
            one.setPixel(0, 0, color);
            return developPhoto(one, edits).pixel(0, 0);
        };
        const auto distance = [](QRgb a, QRgb b) {
            return std::max({qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))});
        };
        const auto luma = [](QRgb c) { return 0.2126 * qRed(c) + 0.7152 * qGreen(c) + 0.0722 * qBlue(c); };
        const QRgb dark = qRgb(25, 25, 25), middle = qRgb(128, 128, 128), bright = qRgb(235, 235, 235);
        const auto zone = [](Adjustments::GradingZone z, int hue, int saturation, int luminance = 0) {
            Adjustments edits;
            edits.values[Adjustments::gradingControl(z, 0)] = hue;
            edits.values[Adjustments::gradingControl(z, 1)] = saturation;
            edits.values[Adjustments::gradingControl(z, 2)] = luminance;
            return edits;
        };

        // A hue alone, without saturation, is no grade.
        QCOMPARE(developed(dark, zone(Adjustments::ShadowZone, 220, 0)), dark);
        // Teal shadows color the dark patch and leave the bright one; orange highlights the reverse.
        const auto teal = zone(Adjustments::ShadowZone, 190, 100);
        const QRgb tealDark = developed(dark, teal);
        QVERIFY(qBlue(tealDark) > qRed(tealDark) + 20 && qGreen(tealDark) > qRed(tealDark) + 10);
        // Where no channel clips, the tint keeps the brightness.
        const QRgb shadow = qRgb(55, 55, 55), tealShadow = developed(shadow, teal);
        QVERIFY(qBlue(tealShadow) > qRed(tealShadow) + 20);
        QVERIFY2(qAbs(luma(tealShadow) - luma(shadow)) <= 1, qPrintable(QString::number(tealShadow, 16)));
        QVERIFY(distance(developed(bright, teal), bright) <= 1);
        const auto warm = zone(Adjustments::HighlightZone, 30, 100);
        const QRgb warmBright = developed(bright, warm);
        QVERIFY(qRed(warmBright) > qBlue(warmBright) + 30);
        QVERIFY(qAbs(luma(warmBright) - luma(bright)) <= 2);
        QVERIFY(distance(developed(dark, warm), dark) <= 1);
        // Midtones color the middle and fade toward both ends.
        const auto green = zone(Adjustments::MidtoneZone, 120, 100);
        const int inMiddle = distance(developed(middle, green), middle);
        QVERIFY(inMiddle > 20);
        QVERIFY(distance(developed(dark, green), dark) < inMiddle / 4 && distance(developed(bright, green), bright) < inMiddle / 4);
        QVERIFY(distance(developed(qRgb(4, 4, 4), green), qRgb(4, 4, 4)) <= 1);
        QVERIFY(distance(developed(qRgb(251, 251, 251), green), qRgb(251, 251, 251)) <= 1);
        // Luminance lifts or lowers its zone.
        QVERIFY(luma(developed(dark, zone(Adjustments::ShadowZone, 0, 0, 100))) > luma(dark) + 30);
        QVERIFY(luma(developed(bright, zone(Adjustments::HighlightZone, 0, 0, -100))) < luma(bright) - 30);

        // The same grade in every zone grades every tone alike: the weights sum to 1.
        Adjustments everywhere;
        for (int z = 0; z < Adjustments::GradingZones; ++z) {
            everywhere.values[Adjustments::gradingControl(Adjustments::GradingZone(z), 0)] = 260;
            everywhere.values[Adjustments::gradingControl(Adjustments::GradingZone(z), 1)] = 40;
        }
        const QRgb firstShift = developed(qRgb(60, 60, 60), everywhere);
        for (int gray = 60; gray <= 200; gray += 5) {
            const QRgb out = developed(qRgb(gray, gray, gray), everywhere);
            QVERIFY2(qAbs((qBlue(out) - qRed(out)) - (qBlue(firstShift) - qRed(firstShift))) <= 1, qPrintable(QString::number(gray)));
        }

        // Balance toward the highlights gives them the middle; Blending widens the shadows' reach.
        Adjustments balanced = warm;
        balanced.values[Adjustments::GradingBalance] = 100;
        QVERIFY(distance(developed(middle, balanced), middle) > distance(developed(middle, warm), middle) + 10);
        Adjustments blended = teal;
        blended.values[Adjustments::GradingBlending] = 100;
        const QRgb lowMiddle = qRgb(80, 80, 80);
        QVERIFY(distance(developed(lowMiddle, blended), lowMiddle) > distance(developed(lowMiddle, teal), lowMiddle) + 3);
        Adjustments narrow = teal;
        narrow.values[Adjustments::GradingBlending] = -100;
        QVERIFY(distance(developed(lowMiddle, narrow), lowMiddle) < distance(developed(lowMiddle, teal), lowMiddle));

        // A black and white photo is split-toned.
        Adjustments split = teal;
        split.values[Adjustments::gradingControl(Adjustments::HighlightZone, 0)] = 40;
        split.values[Adjustments::gradingControl(Adjustments::HighlightZone, 1)] = 80;
        split.values[Adjustments::Monochrome] = 1;
        const QRgb splitDark = developed(qRgb(30, 60, 20), split), splitBright = developed(qRgb(240, 220, 200), split);
        QVERIFY(qBlue(splitDark) > qRed(splitDark) && qRed(splitBright) > qBlue(splitBright));

        // At 16 bits a grade gives what it does at 8, within rounding.
        QImage ramp(256, 1, QImage::Format_RGB32);
        for (int x = 0; x < 256; ++x)
            ramp.setPixel(x, 0, qRgb(x, 255 - x / 2, x / 3));
        Adjustments all = split;
        all.values[Adjustments::Monochrome] = 0;
        all.values[Adjustments::gradingControl(Adjustments::MidtoneZone, 2)] = -40;
        all.values[Adjustments::GradingBalance] = -30;
        const QImage eight = developPhoto(ramp, all);
        const QImage sixteen = developPhoto(ramp, all, true).convertToFormat(QImage::Format_RGB32);
        for (int x = 0; x < 256; ++x)
            QVERIFY2(distance(eight.pixel(x, 0), sixteen.pixel(x, 0)) <= 1, qPrintable(QString::number(x)));
    }

    void balancesWhiteAndMovesTheEndpoints() {
        // Both 0 is no change at all; a warmer temperature raises red and lowers blue, keeping gray's luminance.
        QCOMPARE(whiteBalanceGains(0, 0), (std::array<double, 3>{1, 1, 1}));
        const auto warm = whiteBalanceGains(50, 0);
        QVERIFY(warm[0] > 1 && warm[2] < 1);
        QVERIFY(qAbs(0.2126 * warm[0] + 0.7152 * warm[1] + 0.0722 * warm[2] - 1) < 1e-12);
        const auto magenta = whiteBalanceGains(0, 50);
        QVERIFY(magenta[1] < magenta[0] && magenta[0] == magenta[2]);

        // Gray patches under different casts come out neutral after picking them.
        for (const QRgb cast : {qRgb(150, 140, 110), qRgb(110, 128, 160), qRgb(140, 160, 135), qRgb(200, 170, 190)}) {
            const auto balance = neutralWhiteBalance(qRed(cast) / 255.0, qGreen(cast) / 255.0, qBlue(cast) / 255.0);
            QVERIFY(balance);
            QImage patch(4, 4, QImage::Format_RGB32);
            patch.fill(cast);
            Adjustments edits;
            edits.values[Adjustments::Temperature] = balance->temperature;
            edits.values[Adjustments::Tint] = balance->tint;
            const QRgb out = developPhoto(patch, edits).pixel(1, 1);
            const int spread = std::max({qRed(out), qGreen(out), qBlue(out)}) - std::min({qRed(out), qGreen(out), qBlue(out)});
            QVERIFY2(spread <= 2, qPrintable(QString("%1 -> %2 (%3, %4)").arg(cast, 8, 16).arg(out, 8, 16)
                                                 .arg(balance->temperature).arg(balance->tint)));
        }
        // A pick stays neutral in a Display P3 or Adobe RGB export, where the photo is developed in
        // other primaries: the gains carry the cast over, not themselves.
        for (const QRgb cast : {qRgb(150, 140, 110), qRgb(110, 128, 160)}) {
            const auto balance = *neutralWhiteBalance(qRed(cast) / 255.0, qGreen(cast) / 255.0, qBlue(cast) / 255.0);
            QImage patch(4, 4, QImage::Format_RGB32);
            patch.fill(cast);
            patch.setColorSpace(QColorSpace::SRgb);
            Adjustments edits;
            edits.values[Adjustments::Temperature] = balance.temperature;
            edits.values[Adjustments::Tint] = balance.tint;
            for (const ExportProfile profile : {ExportProfile::DisplayP3, ExportProfile::AdobeRgb}) {
                const QRgb out = developPhoto(patch.convertedToColorSpace(workingColorSpace(profile)), edits)
                                     .convertedToColorSpace(QColorSpace::SRgb).pixel(1, 1);
                const int spread = std::max({qRed(out), qGreen(out), qBlue(out)}) - std::min({qRed(out), qGreen(out), qBlue(out)});
                QVERIFY2(spread <= 2, qPrintable(QString("profile %1: %2 -> %3").arg(int(profile)).arg(cast, 8, 16).arg(out, 8, 16)));
            }
        }
        // A temperature clamped at its end gets the tint that matches it.
        {
            const auto clamped = *neutralWhiteBalance(1.0, 0.6, 0.06);
            QCOMPARE(clamped.temperature, -100);
            const auto gains = whiteBalanceGains(clamped.temperature, clamped.tint);
            const double r = 1.0 * gains[0], g = std::pow((0.6 + 0.055) / 1.055, 2.4) * gains[1];
            QVERIFY2(qAbs(std::log2(g / r)) < 0.01, qPrintable(QString::number(std::log2(g / r))));
        }

        // Too dark to judge, or a channel at zero.
        QVERIFY(!neutralWhiteBalance(0.01, 0.01, 0.01));
        QVERIFY(!neutralWhiteBalance(0.5, 0.5, 0));
        // A cast beyond the sliders clamps to their ends.
        const auto extreme = neutralWhiteBalance(1.0, 0.5, 0.05);
        QVERIFY(extreme && extreme->temperature == -100);

        // A stepped gray target: nine steps from black to white.
        QImage steps(9, 1, QImage::Format_RGB32);
        for (int i = 0; i < 9; ++i)
            steps.setPixel(i, 0, qRgb(std::min(255, i * 32), std::min(255, i * 32), std::min(255, i * 32)));
        const auto developed = [&](int whites, int blacks) {
            Adjustments edits;
            edits.values[Adjustments::Whites] = whites;
            edits.values[Adjustments::Blacks] = blacks;
            const QImage image = developPhoto(steps, edits);
            QList<int> values;
            for (int i = 0; i < 9; ++i) {
                const QRgb p = image.pixel(i, 0);
                // Gray stays gray.
                if (qRed(p) != qGreen(p) || qGreen(p) != qBlue(p))
                    return QList<int>();
                values << qRed(p);
            }
            return values;
        };
        // Monotonic with every exposure, contrast, and endpoint, and every white balance: a brighter
        // input never renders darker, even where exposure and contrast push far past white.
        QImage ramp(256, 1, QImage::Format_RGB32);
        for (int x = 0; x < 256; ++x)
            ramp.setPixel(x, 0, qRgb(x, x, x));
        for (const int exposure : {-300, 0, 300})
            for (const int contrast : {-100, 0, 100})
                for (const int whites : {-100, 0, 100})
                    for (const int blacks : {-100, 0, 100})
                        for (const int temperature : {-100, 0, 100}) {
                            Adjustments edits;
                            edits.values[Adjustments::Exposure] = exposure;
                            edits.values[Adjustments::Contrast] = contrast;
                            edits.values[Adjustments::Whites] = whites;
                            edits.values[Adjustments::Blacks] = blacks;
                            edits.values[Adjustments::Temperature] = temperature;
                            const QImage out = developPhoto(ramp, edits);
                            for (int x = 1; x < 256; ++x) {
                                const QRgb a = out.pixel(x - 1, 0), b = out.pixel(x, 0);
                                if (qRed(b) < qRed(a) || qGreen(b) < qGreen(a) || qBlue(b) < qBlue(a))
                                    QFAIL(qPrintable(QString("exposure %1 contrast %2 whites %3 blacks %4 temperature %5: "
                                                             "%6 -> %7 at %8")
                                                         .arg(exposure).arg(contrast).arg(whites).arg(blacks)
                                                         .arg(temperature).arg(a, 8, 16).arg(b, 8, 16).arg(x)));
                            }
                        }
        const QList<int> plain = developed(0, 0);
        QCOMPARE(plain.first(), 0);
        QCOMPARE(plain.last(), 255);
        for (const auto &[whites, blacks] : {std::pair{0, -60}, std::pair{0, 60}, std::pair{60, 0}, std::pair{-60, 0},
                                             std::pair{100, -100}, std::pair{-100, 100}}) {
            const QList<int> moved = developed(whites, blacks);
            QVERIFY(!moved.isEmpty());
            // The order of the steps is kept.
            for (int i = 1; i < 9; ++i)
                QVERIFY(moved[i] >= moved[i - 1]);
            if (blacks < 0)
                QVERIFY(moved[1] < plain[1] && moved[0] == 0);  // Crushed: the first step falls to black.
            if (blacks > 0)
                QVERIFY(moved[0] > 0);                         // Lifted: black is no longer black.
            if (whites > 0)
                QVERIFY(moved[7] > plain[7] && moved[8] == 255);  // Clipped: the last steps reach white.
            if (whites < 0)
                QVERIFY(moved[8] < 255);                         // Dimmed: white is no longer white.
            // The other end doesn't move.
            if (!blacks)
                QVERIFY(qAbs(moved[1] - plain[1]) <= 2 && moved[0] == 0);
            if (!whites)
                QVERIFY(qAbs(moved[7] - plain[7]) <= 2 && moved[8] == 255);
        }
    }

    void developsExportsAndProtectsTheOriginal() {
        QTemporaryDir dir;
        QImage source(32, 20, QImage::Format_RGB32);
        source.fill(QColor(72, 82, 95));
        const auto path = dir.filePath("source.png");
        QVERIFY(source.save(path));
        Backend backend;
        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.importPhotos({QUrl::fromLocalFile(path)});
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.name(), QString("source.png"));
        QCOMPARE(backend.dimensions(), QSize(32, 20));

        backend.adjust(Adjustments::Exposure, 50);
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QVERIFY(backend.dirty());
        QVERIFY(backend.preview().pixelColor(0, 0).red() > 72);
        backend.undo();
        QVERIFY(!backend.dirty());
        QVERIFY(!backend.canUndo());
        backend.redo();
        backend.rotate(true);
        QCOMPARE(backend.dimensions(), QSize(20, 32));

        backend.exportPhoto(QUrl::fromLocalFile(path));
        QCOMPARE(status.last().first().toInt(), 3);
        QCOMPARE(QImage(path).pixelColor(0, 0), QColor(72, 82, 95));
        const auto exportPath = dir.filePath("result.png");
        backend.exportPhoto(QUrl::fromLocalFile(exportPath));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(exportPath).size(), QSize(20, 32));
        QVERIFY(!backend.dirty());
    }

    void drawsTextWatermarks() {
        QImage photo(400, 300, QImage::Format_RGB32);
        photo.fill(qRgb(90, 110, 130));
        photo.setColorSpace(QColorSpace::SRgb);
        photo.setDotsPerMeterX(5000);
        // The changed pixels' bounding box, and the strongest change in any channel.
        const auto changed = [&](const QImage &marked) {
            QRect box;
            int strongest = 0;
            for (int y = 0; y < marked.height(); ++y)
                for (int x = 0; x < marked.width(); ++x) {
                    const QRgb a = photo.pixel(x, y), b = marked.pixel(x, y);
                    const int change = std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                                                 std::abs(qBlue(a) - qBlue(b))});
                    if (change > 0)
                        box |= QRect(x, y, 1, 1);
                    strongest = std::max(strongest, change);
                }
            return std::pair{box, strongest};
        };
        Watermark mark;
        // No text, or only spaces, changes nothing.
        QCOMPARE(applyWatermark(photo, mark), photo);
        mark.text = "   ";
        QCOMPARE(applyWatermark(photo, mark), photo);
        // Invalid watermarks draw nothing and fail.
        for (const Watermark &bad : {Watermark{"A", 5, 4, 60}, Watermark{"A", 0, 0, 60}, Watermark{"A", 0, 21, 60},
                                     Watermark{"A", 0, 4, 9}, Watermark{"A", 0, 4, 101},
                                     Watermark{"a\nb", 0, 4, 60}, Watermark{QString(101, 'x'), 0, 4, 60}})
            QVERIFY(applyWatermark(photo, bad).isNull());
        QVERIFY(isValidWatermarkText(QString(100, 'x')));
        QVERIFY(!isValidWatermarkText(QString("a") + QChar(0x2028) + "b"));
        // Counted by code point: 100 emoji fit, 101 don't.
        const QString emoji = QString::fromUcs4(U"\U0001F4F7");
        QVERIFY(isValidWatermarkText(emoji.repeated(100)));
        QVERIFY(!isValidWatermarkText(emoji.repeated(101)));
        // Bidirectional overrides and isolates and lone surrogates are refused; the joiners Arabic
        // needs are fine.
        for (const char16_t refused : {char16_t(0x202e), char16_t(0x202a), char16_t(0x2066), char16_t(0x2069),
                                       char16_t(0xd83d)})
            QVERIFY(!isValidWatermarkText(QString("ab") + QChar(refused)));
        QVERIFY(isValidWatermarkText(QString::fromUtf8("لا") + QChar(0x200d) + QChar(0x200c) + "x"));

        // Each position marks only its own region, inside the 3% margin (9 px of 300).
        mark.text = "© Ann Example";
        const int margin = 9;
        for (const int position : {int(Watermark::BottomRight), int(Watermark::BottomLeft), int(Watermark::TopRight),
                                   int(Watermark::TopLeft), int(Watermark::Center)}) {
            mark.position = position;
            const QImage marked = applyWatermark(photo, mark);
            QCOMPARE(marked.format(), QImage::Format_RGB32);
            QCOMPARE(marked.size(), photo.size());
            QCOMPARE(marked.colorSpace(), photo.colorSpace());
            QCOMPARE(marked.dotsPerMeterX(), 5000);
            const auto [box, strongest] = changed(marked);
            QVERIFY2(!box.isEmpty(), qPrintable(QString::number(position)));
            QVERIFY(strongest > 40);
            // The text is about 4% of 300 tall, with its shadow a little more.
            QVERIFY2(box.height() <= 30, qPrintable(QString::number(box.height())));
            const QRect inside(margin, margin, 400 - 2 * margin, 300 - 2 * margin);
            QVERIFY(inside.adjusted(-2, -2, 2, 2).contains(box));
            const QPoint centre = box.center();
            switch (position) {
            case Watermark::BottomRight: QVERIFY(centre.x() > 250 && centre.y() > 250); break;
            case Watermark::BottomLeft: QVERIFY(centre.x() < 150 && centre.y() > 250); break;
            case Watermark::TopRight: QVERIFY(centre.x() > 250 && centre.y() < 50); break;
            case Watermark::TopLeft: QVERIFY(centre.x() < 150 && centre.y() < 50); break;
            default: QVERIFY(std::abs(centre.x() - 200) < 20 && std::abs(centre.y() - 150) < 20);
            }
        }
        // A larger size covers more, and a lower opacity changes less.
        mark.position = Watermark::BottomRight;
        const auto [small, smallStrongest] = changed(applyWatermark(photo, mark));
        mark.size = 10;
        const auto [large, largeStrongest] = changed(applyWatermark(photo, mark));
        QVERIFY(large.height() > 2 * small.height());
        mark.size = 4;
        mark.opacity = 20;
        const auto [faint, faintStrongest] = changed(applyWatermark(photo, mark));
        QVERIFY(faintStrongest > 0);
        QVERIFY2(faintStrongest * 2 < smallStrongest, qPrintable(QString("%1 %2").arg(faintStrongest).arg(smallStrongest)));
        mark.opacity = 60;

        // Text too wide for the image shrinks to fit within the margins, at its largest size too.
        mark.text = QString(100, 'W');
        mark.size = 20;
        const auto [wide, wideStrongest] = changed(applyWatermark(photo, mark));
        QVERIFY(!wide.isEmpty());
        QVERIFY2(QRect(margin - 2, margin - 2, 400 - 2 * margin + 4, 300 - 2 * margin + 4).contains(wide),
                 qPrintable(QString("%1 %2 %3 %4").arg(wide.x()).arg(wide.y()).arg(wide.width()).arg(wide.height())));
        // Arabic text draws.
        mark.text = QString::fromUtf8("مختبر الصور");
        mark.size = 6;
        QVERIFY(!changed(applyWatermark(photo, mark)).first.isEmpty());

        // Every pixel the text doesn't touch keeps its exact value, even semi-transparent ones.
        QImage translucent(200, 100, QImage::Format_ARGB32);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 200; ++x)
                translucent.setPixel(x, y, qRgba(200, 100 + y, x, (x * 7 + y) % 256));
        mark.text = "Ann";
        mark.position = Watermark::Center;
        const QImage overTranslucent = applyWatermark(translucent, mark);
        QCOMPARE(overTranslucent.pixel(3, 3), translucent.pixel(3, 3));
        QCOMPARE(overTranslucent.pixel(1, 3), translucent.pixel(1, 3));
        int untouchedDiffering = 0, touched = 0;
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 200; ++x) {
                const bool inside = std::abs(x - 100) < 60 && std::abs(y - 50) < 20;
                const bool same = overTranslucent.pixel(x, y) == translucent.pixel(x, y);
                untouchedDiffering += !inside && !same;
                touched += inside && !same;
            }
        QCOMPARE(untouchedDiffering, 0);
        QVERIFY(touched > 0);
        mark.position = Watermark::BottomRight;

        // Alpha is kept: a transparent pixel outside the text stays transparent.
        QImage clear(200, 100, QImage::Format_ARGB32);
        clear.fill(Qt::transparent);
        mark.text = "Ann";
        const QImage overClear = applyWatermark(clear, mark);
        QCOMPARE(overClear.format(), QImage::Format_ARGB32);
        QCOMPARE(qAlpha(overClear.pixel(0, 0)), 0);
        bool drawn = false;
        for (int y = 0; y < 100 && !drawn; ++y)
            for (int x = 0; x < 200 && !drawn; ++x)
                drawn = qAlpha(overClear.pixel(x, y)) > 0;
        QVERIFY(drawn);
    }

    void sharpensForOutputByLevel() {
        // A soft vertical edge between two greys, as resizing leaves one.
        QImage edge(40, 20, QImage::Format_RGB32);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 40; ++x) {
                const int value = x < 18 ? 80 : x > 21 ? 170 : 80 + (x - 17) * 18;
                edge.setPixel(x, y, qRgb(value, value, value));
            }
        edge.setColorSpace(QColorSpace::SRgb);
        QCOMPARE(sharpenForOutput(edge, OutputSharpening::Off), edge);
        // Each level steepens the edge more, overshooting on both sides, and leaves flat areas alone.
        int previousSpread = 90;
        for (const auto level : {OutputSharpening::Low, OutputSharpening::Standard, OutputSharpening::High}) {
            const QImage sharp = sharpenForOutput(edge, level);
            QCOMPARE(sharp.size(), edge.size());
            QCOMPARE(sharp.colorSpace(), edge.colorSpace());
            QVERIFY(!sharp.hasAlphaChannel());
            int lowest = 255, highest = 0;
            for (int x = 0; x < 40; ++x) {
                lowest = std::min(lowest, qRed(sharp.pixel(x, 10)));
                highest = std::max(highest, qRed(sharp.pixel(x, 10)));
            }
            QVERIFY2(highest - lowest > previousSpread, qPrintable(QString::number(highest - lowest)));
            previousSpread = highest - lowest;
            QCOMPARE(sharp.pixel(3, 10), edge.pixel(3, 10));
            QCOMPARE(sharp.pixel(36, 10), edge.pixel(36, 10));
            // Grey stays grey.
            QCOMPARE(qRed(sharp.pixel(17, 10)), qBlue(sharp.pixel(17, 10)));
        }
        // Exactly an opacity-weighted unsharp mask: a plain 2D reference on random pixels, with and
        // without alpha, at every small size where the edges repeat, and a larger one.
        quint32 seed = 12345;
        const auto next = [&] { return int((seed = seed * 1664525u + 1013904223u) >> 24); };
        const int weights[] = {23, 234, 510, 234, 23};
        const auto reference = [&](const QImage &random, double amount) {
            const bool alpha = random.hasAlphaChannel();
            QImage expected = random;
            for (int y = 0; y < random.height(); ++y)
                for (int x = 0; x < random.width(); ++x) {
                    const QRgb p = random.pixel(x, y);
                    long long sums[4] = {0, 0, 0, 0};
                    for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i) {
                            const QRgb q = random.pixel(std::clamp(x + i, 0, random.width() - 1),
                                                        std::clamp(y + j, 0, random.height() - 1));
                            const long long w = (long long)weights[i + 2] * weights[j + 2] * (alpha ? qAlpha(q) : 1);
                            sums[0] += w * qRed(q);
                            sums[1] += w * qGreen(q);
                            sums[2] += w * qBlue(q);
                            sums[3] += w;
                        }
                    if ((alpha && qAlpha(p) == 0) || sums[3] == 0)
                        continue;
                    const int values[3] = {qRed(p), qGreen(p), qBlue(p)};
                    int out[3];
                    for (int c = 0; c < 3; ++c) {
                        const double difference = values[c] - double(sums[c]) / double(sums[3]);
                        out[c] = std::abs(difference) < 3
                                     ? values[c]
                                     : std::clamp(int(std::lround(values[c] + amount * difference)), 0, 255);
                    }
                    expected.setPixel(x, y, qRgba(out[0], out[1], out[2], qAlpha(p)));
                }
            return expected;
        };
        for (const bool alpha : {false, true})
            for (const QSize size : {QSize(1, 1), QSize(1, 6), QSize(6, 1), QSize(2, 3), QSize(4, 4), QSize(5, 2),
                                     QSize(23, 17)}) {
                QImage random(size, alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
                for (int y = 0; y < size.height(); ++y)
                    for (int x = 0; x < size.width(); ++x)
                        random.setPixel(x, y, qRgba(next(), next(), next(), alpha ? (next() < 60 ? 0 : next()) : 255));
                for (const auto &[level, amount] : {std::pair{OutputSharpening::Low, 0.35},
                                                    {OutputSharpening::Standard, 0.7}, {OutputSharpening::High, 1.2}})
                    QCOMPARE(sharpenForOutput(random, level), reference(random, amount));
            }
        // At an alpha edge, the transparent pixels' hidden color makes no rim: an opaque grey square
        // stays grey at its border whether the transparent pixels hold white or black.
        for (const QRgb hidden : {qRgba(255, 255, 255, 0), qRgba(0, 0, 0, 0)}) {
            QImage square(20, 20, QImage::Format_ARGB32);
            square.fill(hidden);
            for (int y = 5; y < 15; ++y)
                for (int x = 5; x < 15; ++x)
                    square.setPixel(x, y, qRgba(128, 128, 128, 255));
            const QImage sharp = sharpenForOutput(square, OutputSharpening::High);
            for (const QPoint border : {QPoint(5, 5), QPoint(14, 9), QPoint(9, 14), QPoint(14, 14)})
                QCOMPARE(sharp.pixel(border), qRgba(128, 128, 128, 255));
            QCOMPARE(sharp.pixel(0, 0), hidden);
        }
        // Differences below the threshold, like fine noise, are left as they are.
        QImage noise(30, 30, QImage::Format_RGB32);
        for (int y = 0; y < 30; ++y)
            for (int x = 0; x < 30; ++x)
                noise.setPixel(x, y, qRgb(120 + (x + y) % 2, 120, 121 - (x * y) % 2));
        QCOMPARE(sharpenForOutput(noise, OutputSharpening::High), noise);
        // Alpha is kept as it was.
        QImage translucent(20, 10, QImage::Format_ARGB32);
        for (int x = 0; x < 20; ++x)
            for (int y = 0; y < 10; ++y)
                translucent.setPixel(x, y, qRgba(x < 10 ? 40 : 200, 90, 90, x * 12));
        const QImage kept = sharpenForOutput(translucent, OutputSharpening::High);
        QVERIFY(kept.hasAlphaChannel());
        for (int x = 0; x < 20; ++x)
            QCOMPARE(qAlpha(kept.pixel(x, 5)), x * 12);
        QVERIFY(qRed(kept.pixel(9, 5)) < 40 && qRed(kept.pixel(10, 5)) > 200);
    }

    void fitsALongEdgeAndEncodesAtAChosenQuality() {
        QImage wide(3000, 2000, QImage::Format_RGB32);
        wide.fill(Qt::darkCyan);
        QCOMPARE(fitLongEdge(wide, 1500).size(), QSize(1500, 1000));
        QCOMPARE(fitLongEdge(wide.transformed(QTransform().rotate(90)), 1500).size(), QSize(1000, 1500));
        // The shorter side rounds, and never reaches 0.
        QCOMPARE(fitLongEdge(wide, 1000).size(), QSize(1000, 667));
        QCOMPARE(fitLongEdge(QImage(4000, 10, QImage::Format_RGB32), 100).size(), QSize(100, 1));
        // Off, or already within it: the same image, never enlarged.
        QCOMPARE(fitLongEdge(wide, 0).size(), wide.size());
        QCOMPARE(fitLongEdge(wide, 3000).size(), wide.size());
        QCOMPARE(fitLongEdge(wide, 9000).size(), wide.size());
        QCOMPARE(fitLongEdge(wide, 3000).cacheKey(), wide.cacheKey());
        // The sRGB label stays.
        wide.setColorSpace(QColorSpace::SRgb);
        QCOMPARE(fitLongEdge(wide, 100).colorSpace(), QColorSpace(QColorSpace::SRgb));

        // Detail, so the quality matters to the size.
        QImage noisy(400, 300, QImage::Format_RGB32);
        quint32 seed = 1;
        for (int y = 0; y < noisy.height(); ++y)
            for (int x = 0; x < noisy.width(); ++x) {
                seed = seed * 1664525u + 1013904223u;
                noisy.setPixel(x, y, 0xff000000u | (seed >> 8));
            }
        const auto standard = encodePhotoBytes(noisy, "out.jpg");
        QCOMPARE(jpegLuminanceDc(standard), 2);
        const auto low = encodePhotoBytes(noisy, "out.jpg", 30);
        QCOMPARE(jpegLuminanceDc(low), 27);
        QVERIFY2(low.size() * 2 < standard.size(), qPrintable(QString("%1 %2").arg(low.size()).arg(standard.size())));
        // PNG is lossless: the quality changes nothing.
        QCOMPARE(encodePhotoBytes(noisy, "out.png", 30), encodePhotoBytes(noisy, "out.png"));
        QTemporaryDir dir;
        const auto path = dir.filePath("written.jpg");
        QVERIFY(writePhoto(noisy, path, false, 30));
        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QCOMPARE(written.readAll(), low);
    }

    void cropsAndRotatesAtFullResolution() {
        QTemporaryDir dir;
        QImage source(1600, 1200, QImage::Format_RGB32);
        source.fill(Qt::red);
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 800; ++x)
                source.setPixelColor(x, y, Qt::blue);
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(!backend.busy());
        backend.applyCrop(QRectF(0, 0, 0.5, 0.25));
        QCOMPARE(backend.dimensions(), QSize(800, 300));
        QCOMPARE(backend.preview().size(), QSize(640, 240));

        backend.rotate(true);
        QCOMPARE(backend.dimensions(), QSize(300, 800));
        QCOMPARE(backend.cropRect(), QRectF(0.75, 0, 0.25, 0.5));
        backend.rotate(false);
        QCOMPARE(backend.cropRect(), QRectF(0, 0, 0.5, 0.25));
        backend.undo();
        QCOMPARE(backend.dimensions(), QSize(300, 800));
        backend.undo();
        QCOMPARE(backend.dimensions(), QSize(800, 300));
        backend.redo();

        const auto output = dir.filePath("crop.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QImage exported(output);
        QCOMPARE(exported.size(), QSize(300, 800));
        QCOMPARE(exported.pixelColor(150, 400), QColor(Qt::blue));

        backend.applyCrop(QRectF(0, 0, 1, 1));
        QCOMPARE(backend.dimensions(), QSize(1200, 1600));
        QCOMPARE(QImage(input).size(), QSize(1600, 1200));
    }

    // Detail (issue #19) on synthetic targets: a soft edge between two flat fields, with luminance
    // noise, and a gray field with color noise. The measures are in 8-bit gray levels.
    static int hashedNoise(int x, int y, int salt, int amplitude) {
        uint32_t bits = uint32_t(x) * 0x9e3779b1u ^ uint32_t(y) * 0x85ebca77u ^ uint32_t(salt) * 0xc2b2ae3du;
        bits ^= bits >> 15;
        bits *= 0x2c1b3c6du;
        bits ^= bits >> 12;
        return int(bits % uint32_t(2 * amplitude + 1)) - amplitude;
    }
    // 240 by 120: 70 left of x = 120 and 180 right, rising over 6 px, with luminance noise of ±6.
    static QImage edgeTarget() {
        QImage image(240, 120, QImage::Format_ARGB32);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const double t = std::clamp((x - 117) / 6.0, 0.0, 1.0);
                const int level = qRound(70 + 110 * t * t * (3 - 2 * t)) + hashedNoise(x, y, 1, 6);
                image.setPixel(x, y, qRgb(level, level, level));
            }
        return image;
    }
    // The steepest rise across the edge, averaged over the middle rows.
    static double edgeRise(const QImage &image) {
        double sum = 0;
        for (int y = 20; y < 100; ++y) {
            int steepest = 0;
            for (int x = 108; x < 132; ++x)
                steepest = std::max(steepest, qGray(image.pixel(x + 1, y)) - qGray(image.pixel(x, y)));
            sum += steepest;
        }
        return sum / 80;
    }
    // The standard deviation of f over a rectangle.
    static double deviation(const QImage &image, const QRect &area, const std::function<double(QRgb)> &f) {
        double sum = 0, squares = 0;
        for (int y = area.top(); y <= area.bottom(); ++y)
            for (int x = area.left(); x <= area.right(); ++x) {
                const double value = f(image.pixel(x, y));
                sum += value;
                squares += value * value;
            }
        const double n = double(area.width()) * area.height();
        return std::sqrt(std::max(0.0, squares / n - (sum / n) * (sum / n)));
    }
    static double flatNoise(const QImage &image) {
        return deviation(image, QRect(20, 20, 70, 80), [](QRgb p) { return qGray(p); });
    }
    // How far the bright side overshoots its own level next to the edge.
    static double halo(const QImage &image) {
        double sum = 0;
        for (int y = 20; y < 100; ++y) {
            int brightest = 0;
            for (int x = 120; x < 132; ++x)
                brightest = std::max(brightest, qGray(image.pixel(x, y)));
            sum += brightest;
        }
        double plateau = 0;
        for (int y = 20; y < 100; ++y)
            for (int x = 170; x < 230; ++x)
                plateau += qGray(image.pixel(x, y));
        return sum / 80 - plateau / (80 * 60);
    }
    static Adjustments detail(int amount, int radius, int masking, int noise, int colorNoise) {
        Adjustments edits;
        edits.values[Adjustments::SharpenAmount] = amount;
        edits.values[Adjustments::SharpenRadius] = radius;
        edits.values[Adjustments::SharpenMasking] = masking;
        edits.values[Adjustments::NoiseReduction] = noise;
        edits.values[Adjustments::ColorNoiseReduction] = colorNoise;
        return edits;
    }
    static int largestChannelDifference(const QImage &a, const QImage &b) {
        int largest = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x) {
                const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
                largest = std::max({largest, std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)),
                                    std::abs(qBlue(p) - qBlue(q))});
            }
        return largest;
    }

    void sharpensEdgesWithoutRaisingFlatNoise() {
        const QImage target = edgeTarget();
        const QImage plain = applyEffects(target, {});
        QCOMPARE(plain, target);
        // The radius and masking alone change nothing.
        QCOMPARE(applyEffects(target, detail(0, 20, 100, 0, 0)), target);
        const QImage unmasked = applyEffects(target, detail(100, 0, 0, 0, 0));
        const QImage masked = applyEffects(target, detail(100, 0, 70, 0, 0));
        const double rise = edgeRise(target), noise = flatNoise(target);
        qInfo("edge rise %.1f → %.1f unmasked, %.1f masked; flat noise %.2f → %.2f, %.2f; halo %.1f → %.1f, %.1f", rise,
              edgeRise(unmasked), edgeRise(masked), noise, flatNoise(unmasked), flatNoise(masked), halo(target),
              halo(unmasked), halo(masked));
        // Sharper edges either way; without masking the noise is sharpened too, with it the flat field
        // is left nearly alone.
        QVERIFY(edgeRise(unmasked) > 1.3 * rise);
        QVERIFY(edgeRise(masked) > 1.3 * rise);
        QVERIFY(flatNoise(unmasked) > 1.3 * noise);
        QVERIFY(flatNoise(masked) < 1.05 * noise);
        // The overshoot beside the edge grows without masking, and masking keeps it near the target's.
        QVERIFY(halo(unmasked) > halo(target) + 5);
        QVERIFY(halo(masked) < halo(target) + 1);
        // A wider radius reaches further from the edge: 3 px brightens the bright side 2 px past the
        // edge more than 1 px does.
        const auto column = [](const QImage &image, int x) {
            double sum = 0;
            for (int y = 20; y < 100; ++y)
                sum += qGray(image.pixel(x, y));
            return sum / 80;
        };
        const QImage wide = applyEffects(target, detail(100, 20, 0, 0, 0));
        QVERIFY2(column(wide, 125) > column(unmasked, 125) + 5,
                 qPrintable(QString("%1 %2").arg(column(wide, 125)).arg(column(unmasked, 125))));
        // Alpha is kept, and 16 bits give the same picture, within the rounding 8 bits does between
        // the steps, which sharpening doubles.
        QImage translucent = target;
        translucent.setPixel(3, 3, qRgba(90, 90, 90, 128));
        QCOMPARE(qAlpha(applyEffects(translucent, detail(100, 0, 0, 100, 100)).pixel(3, 3)), 128);
        const QImage deep = applyEffects(target.convertToFormat(QImage::Format_RGBA64), detail(100, 0, 70, 50, 50));
        QCOMPARE(deep.format(), QImage::Format_RGBA64);
        const int depthDifference = largestChannelDifference(deep.convertToFormat(QImage::Format_ARGB32), applyEffects(target, detail(100, 0, 70, 50, 50)));
        QVERIFY2(depthDifference <= 2, qPrintable(QString::number(depthDifference)));
    }

    void reducesLuminanceAndColorNoiseSeparately() {
        // Gray 128 with color noise that leaves luminance alone, and luminance noise of ±5.
        QImage target(160, 120, QImage::Format_ARGB32);
        for (int y = 0; y < target.height(); ++y)
            for (int x = 0; x < target.width(); ++x) {
                const int red = hashedNoise(x, y, 2, 16), blue = hashedNoise(x, y, 3, 16);
                const int green = -qRound((11 * red + 5 * blue) / 16.0);
                const int level = 128 + hashedNoise(x, y, 4, 5);
                target.setPixel(x, y, qRgb(level + red, level + green, level + blue));
            }
        const QRect middle(10, 10, 140, 100);
        const auto chroma = [&](const QImage &image) {
            return deviation(image, middle, [](QRgb p) { return qBlue(p) - qGray(p); }) +
                   deviation(image, middle, [](QRgb p) { return qRed(p) - qGray(p); });
        };
        const auto luminance = [&](const QImage &image) {
            return deviation(image, middle, [](QRgb p) { return qGray(p); });
        };
        const QImage color = applyEffects(target, detail(0, 0, 0, 0, 100));
        const QImage noise = applyEffects(target, detail(0, 0, 0, 100, 0));
        qInfo("color noise %.2f → %.2f (color), %.2f (luminance); luminance noise %.2f → %.2f, %.2f", chroma(target),
              chroma(color), chroma(noise), luminance(target), luminance(color), luminance(noise));
        // Each acts on its own kind of noise and leaves the other.
        QVERIFY(chroma(color) < 0.4 * chroma(target));
        QVERIFY(std::abs(luminance(color) - luminance(target)) < 0.1 * luminance(target));
        QVERIFY(luminance(noise) < 0.5 * luminance(target));
        QVERIFY(chroma(noise) > 0.85 * chroma(target));
        // Smoothing luminance keeps an edge much stronger than the noise.
        const QImage edge = edgeTarget();
        const QImage smoothed = applyEffects(edge, detail(0, 0, 0, 100, 0));
        QVERIFY(flatNoise(smoothed) < 0.5 * flatNoise(edge));
        QVERIFY(edgeRise(smoothed) > 0.85 * edgeRise(edge));
        // A color edge keeps its colors: the blue side next to it stays blue.
        QImage colors(120, 60, QImage::Format_ARGB32);
        for (int y = 0; y < colors.height(); ++y)
            for (int x = 0; x < colors.width(); ++x)
                colors.setPixel(x, y, x < 60 ? qRgb(200, 60, 40) : qRgb(40, 70, 200));
        const QImage kept = applyEffects(colors, detail(0, 0, 0, 0, 100));
        QVERIFY(qBlue(kept.pixel(61, 30)) > 150 && qRed(kept.pixel(58, 30)) > 150);
    }

    void detailIsMeasuredAtFullResolution() {
        const QImage target = edgeTarget();
        const Adjustments edits = detail(150, 0, 0, 100, 100);
        // At full resolution the change is large; on a preview a tenth of the size, the same radii are
        // under a pixel, so the change is faint.
        QVERIFY(largestChannelDifference(applyEffects(target, edits), target) > 20);
        QVERIFY(largestChannelDifference(applyEffects(target, edits, 0.1), target) <= 3);
        // The same edits give the same pixels each time, however the work is split, and whether the
        // image is shared or not: bands writing to a shared image would each detach it.
        for (const Adjustments &each : {edits, detail(100, 0, 0, 0, 0), detail(0, 0, 0, 0, 100)}) {
            const QImage alone = applyEffects(target.copy(), each);
            for (int i = 0; i < 20; ++i) {
                const QImage held = target;
                QCOMPARE(applyEffects(held, each), alone);
            }
        }
    }

    void readsScopesAndClipping() {
        // Issue #20. 100 by 50: 30 white columns, 20 black, 40 mid gray, and 10 transparent.
        QImage image(100, 50, QImage::Format_ARGB32);
        for (int y = 0; y < 50; ++y)
            for (int x = 0; x < 100; ++x)
                image.setPixel(x, y, x < 30 ? qRgb(255, 255, 255) : x < 50 ? qRgb(0, 0, 0)
                                     : x < 90 ? qRgb(128, 128, 128) : qRgba(255, 255, 255, 0));
        const ScopeReading reading = readScopes(image);
        QCOMPARE(reading.pixels, qint64(90 * 50));
        QCOMPARE(reading.clippedHighlights, qint64(30 * 50));
        QCOMPARE(reading.clippedShadows, qint64(20 * 50));
        // Every visible pixel is neutral, so the vectorscope holds them all in its middle cell.
        constexpr int middle = ScopeReading::ScopeSide / 2;
        const auto total = [](const auto &counts) { return std::accumulate(counts.begin(), counts.end(), 0); };
        QCOMPARE(reading.vectorscope[middle * ScopeReading::ScopeSide + middle], total(reading.vectorscope));
        QCOMPARE(total(reading.vectorscope), 90 * 50);
        QCOMPARE(reading.luminance[ScopeReading::Bins - 1], 30 * 50);
        QCOMPARE(reading.red[0], 20 * 50);
        QCOMPARE(reading.green[128 * ScopeReading::Bins / 256], 40 * 50);

        // A gray a little off neutral lands in the middle cell too. Each pure color lands at its hue's
        // angle (atan2 of Cr over Cb) and near the scope's edge (full primaries reach about 5% past
        // it), not piled into a corner.
        const auto cellOf = [](QRgb color) {
            QImage one(1, 1, QImage::Format_RGB32);
            one.setPixel(0, 0, color);
            const ScopeReading r = readScopes(one);
            const auto at = std::find(r.vectorscope.begin(), r.vectorscope.end(), 1);
            const int i = int(at - r.vectorscope.begin());
            return QPoint(i % ScopeReading::ScopeSide, i / ScopeReading::ScopeSide);
        };
        QCOMPARE(cellOf(qRgb(130, 128, 126)), QPoint(middle, middle));
        const struct { QRgb color; double degrees; } hues[] = {
            {qRgb(255, 0, 0), 108.6}, {qRgb(255, 255, 0), 170.8}, {qRgb(0, 255, 0), 231.7},
            {qRgb(0, 255, 255), 288.6}, {qRgb(0, 0, 255), 350.8}, {qRgb(255, 0, 255), 51.7}};
        for (const auto &hue : hues) {
            const QPoint cell = cellOf(hue.color) - QPoint(middle, middle);
            // Rows count down, so Cr is up.
            const double angle = std::fmod(qRadiansToDegrees(std::atan2(-cell.y(), cell.x())) + 360.0, 360.0);
            QVERIFY2(std::abs(angle - hue.degrees) < 3.0, qPrintable(QString("%1 at %2°").arg(hue.color, 0, 16).arg(angle)));
            const double radius = std::hypot(cell.x(), cell.y());
            QVERIFY2(radius > middle * 0.9 && radius < middle * 1.1, qPrintable(QString::number(radius)));
        }
        QImage colors(2, 1, QImage::Format_RGB32);
        colors.setPixel(0, 0, qRgb(255, 20, 20));
        colors.setPixel(1, 0, qRgb(30, 60, 200));
        const ScopeReading colored = readScopes(colors);
        QCOMPARE(colored.clippedHighlights, qint64(1));
        QCOMPARE(colored.clippedShadows, qint64(0));

        // 16 bits clip at their own maximum and minimum, in color and in gray.
        QImage deep(4, 1, QImage::Format_RGBA64);
        deep.setPixelColor(0, 0, QColor::fromRgba64(65535, 65535, 65535));
        deep.setPixelColor(1, 0, QColor::fromRgba64(65534, 65534, 65534));
        deep.setPixelColor(2, 0, QColor::fromRgba64(1, 1, 1));
        deep.setPixelColor(3, 0, QColor::fromRgba64(0, 300, 300));
        const ScopeReading deepReading = readScopes(deep);
        QCOMPARE(deepReading.clippedHighlights, qint64(1));
        QCOMPARE(deepReading.clippedShadows, qint64(1));
        QCOMPARE(deepReading.luminance[ScopeReading::Bins - 1], 2);
        QImage gray16(2, 1, QImage::Format_Grayscale16);
        reinterpret_cast<quint16 *>(gray16.scanLine(0))[0] = 65500;
        reinterpret_cast<quint16 *>(gray16.scanLine(0))[1] = 65535;
        QCOMPARE(readScopes(gray16).clippedHighlights, qint64(1));
        // RGB32 is opaque even when its unused byte is 0.
        QImage unusedByte(1, 1, QImage::Format_RGB32);
        reinterpret_cast<QRgb *>(unusedByte.scanLine(0))[0] = 0x00ffffff;
        QCOMPARE(readScopes(unusedByte).clippedHighlights, qint64(1));
        // Premultiplied pixels are read unpremultiplied: half-transparent gray isn't a shadow.
        QImage premultiplied(1, 1, QImage::Format_ARGB32_Premultiplied);
        premultiplied.setPixel(0, 0, qPremultiply(qRgba(128, 128, 128, 10)));
        QCOMPARE(readScopes(premultiplied).clippedShadows, qint64(0));

        // The overlay marks what clips, and only that.
        QImage mixed(4, 1, QImage::Format_RGB32);
        mixed.setPixel(0, 0, qRgb(255, 255, 255));
        mixed.setPixel(1, 0, qRgb(0, 0, 0));
        mixed.setPixel(2, 0, qRgb(255, 0, 40));
        mixed.setPixel(3, 0, qRgb(128, 128, 128));
        const QImage overlay = clippingOverlay(mixed).convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(overlay.size(), mixed.size());
        QCOMPARE(overlay.pixel(0, 0), qRgb(255, 40, 40));
        QCOMPARE(overlay.pixel(1, 0), qRgb(40, 110, 255));
        QCOMPARE(overlay.pixel(2, 0), qRgb(170, 60, 220));
        QCOMPARE(qAlpha(overlay.pixel(3, 0)), 0);

        // A large image samples about maxSamples pixels, but counts clipping over all of them.
        QImage large(2000, 1500, QImage::Format_RGB32);
        large.fill(qRgb(255, 255, 255));
        const ScopeReading bounded = readScopes(large);
        QVERIFY(total(bounded.luminance) <= 250000 && total(bounded.luminance) > 150000);
        QCOMPARE(bounded.clippedHighlights, qint64(2000) * 1500);
    }

    void appliesEachEffectWithoutChangingAlpha() {
        QImage source(96, 72, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const int tone = (x < 48 ? 60 : 200) + (x + y) % 14;
                source.setPixelColor(x, y, QColor(tone, tone, tone, x < 5 ? 128 : 255));
            }
        }
        const QImage base = developPhoto(source, {});
        for (int control = Adjustments::Texture; control < firstDetailControl(); ++control) {
            // Issue #21's refinements change Glow, Grain, or Vignette, so they're set with it.
            const int parent = control >= Adjustments::VignetteMidpoint ? Adjustments::Vignette
                             : control >= Adjustments::GrainSize        ? Adjustments::Grain
                             : control > Adjustments::Glow              ? Adjustments::Glow
                                                                        : -1;
            Adjustments refined;
            if (parent >= 0)
                refined.values[parent] = parent == Adjustments::Vignette ? -100 : 100;
            const QImage unrefined = parent >= 0 ? developPhoto(source, refined) : base;
            Adjustments edits = refined;
            edits.values[control] = control == Adjustments::GlowStyle ? Adjustments::GlowStyles - 1 : 100;
            const QImage effect = developPhoto(source, edits);
            QVERIFY2(effect != unrefined, qPrintable(QString("Control %1 did not affect pixels").arg(control)));
            QCOMPARE(effect, developPhoto(source, edits));
            QCOMPARE(effect.pixelColor(0, 0).alpha(), 128);
        }

        Adjustments vignette;
        vignette.values[Adjustments::Vignette] = -100;
        const auto darkEdges = developPhoto(source, vignette);
        QVERIFY(darkEdges.pixelColor(0, 0).red() < base.pixelColor(0, 0).red());
        QCOMPARE(darkEdges.pixelColor(48, 36), base.pixelColor(48, 36));
    }

    void readsPhotosAboveQtsDefaultDecodeLimit() {
        // 9,000 × 8,000 RGB32 needs 288 MB, above Qt's default 256 MiB allocation limit.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("large.png");
        {
            QImage large(9000, 8000, QImage::Format_RGB32);
            QVERIFY(!large.isNull());
            large.fill(Qt::darkCyan);
            QVERIFY(large.save(path));
        }
        const QImage decoded = readPhoto(path);
        QCOMPARE(decoded.size(), QSize(9000, 8000));
        QVERIFY(rawPhotoExtensions().contains("nrw") && rawPhotoExtensions().contains("srw"));
    }

    void exclusiveWriteNeverReplacesAFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(8, 6, QImage::Format_RGB32);
        image.fill(Qt::red);
        // Something appearing at the destination after any earlier check must survive the write.
        const QString path = dir.filePath("raced.jpg");
        QFile existing(path);
        QVERIFY(existing.open(QIODevice::WriteOnly) && existing.write("keep") == 4);
        existing.close();
        QVERIFY(!writePhoto(image, path, false));
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("keep"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::System), QStringList{"raced.jpg"});
        QVERIFY(writePhoto(image, dir.filePath("new.jpg"), false));
        QVERIFY(!QImage(dir.filePath("new.jpg")).isNull());
    }

    void copiedAndExportedFilesGetTheUsualPermissions() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const mode_t mask = ::umask(0);
        ::umask(mask);
        QCOMPARE(newFileMode(), mode_t(0666 & ~mask));
        QImage image(6, 4, QImage::Format_RGB32);
        image.fill(Qt::green);
        const QString source = dir.filePath("source.png");
        QVERIFY(image.save(source));
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const QString copied = copyImportFile(QFileInfo(source), dir.filePath("copies"), {}, [] { return false; });
        QVERIFY(!copied.isEmpty());
        struct stat info {};
        QVERIFY(::stat(QFile::encodeName(copied).constData(), &info) == 0);
        QCOMPARE(info.st_mode & 0777, mode_t(0666 & ~mask));
    }

    void publishingNeverReplacesAnExistingName_data() {
        QTest::addColumn<photo_io_detail::PublishStep>("start");
        QTest::newRow("rename") << photo_io_detail::PublishStep::Rename;
        QTest::newRow("link") << photo_io_detail::PublishStep::Link;
        QTest::newRow("exclusive copy") << photo_io_detail::PublishStep::Copy;
    }

    void publishingNeverReplacesAnExistingName() {
        QFETCH(photo_io_detail::PublishStep, start);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray content(300 * 1024, Qt::Uninitialized);
        for (int i = 0; i < content.size(); ++i)
            content[i] = char(i * 31 % 251);
        const QString staged = dir.filePath(".staged");
        QVERIFY(write(staged, content));
        QVERIFY(::chmod(QFile::encodeName(staged).constData(), 0640) == 0);
        const auto publish = [&](const QString &target, int *error) {
            return photo_io_detail::publishWithoutReplacing(QFile::encodeName(staged), QFile::encodeName(target),
                                                            error, start);
        };

        const QString existing = dir.filePath("existing.jpg");
        QVERIFY(write(existing, "keep"));
        int error = 0;
        QVERIFY(!publish(existing, &error));
        QCOMPARE(error, EEXIST);
        QFile kept(existing);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), QByteArray("keep"));

        // A dangling symlink is an existing name too; nothing may be created through it.
        const QString dangling = dir.filePath("dangling.jpg");
        const QString pointee = dir.filePath("pointee.jpg");
        QVERIFY(QFile::link(pointee, dangling));
        error = 0;
        QVERIFY(!publish(dangling, &error));
        QCOMPARE(error, EEXIST);
        QVERIFY(QFileInfo(dangling).isSymLink());
        QVERIFY(!QFileInfo::exists(pointee));
        QVERIFY(QFileInfo::exists(staged));

        const QString fresh = dir.filePath("fresh.jpg");
        error = -1;
        QVERIFY(publish(fresh, &error));
        QCOMPARE(error, 0);
        QVERIFY(!QFileInfo::exists(staged));
        QFile published(fresh);
        QVERIFY(published.open(QIODevice::ReadOnly));
        QCOMPARE(published.readAll(), content);
        struct stat status {};
        QVERIFY(::stat(QFile::encodeName(fresh).constData(), &status) == 0);
        QCOMPARE(status.st_mode & 07777, mode_t(0640));
    }

    void jpegExportFlattensAlphaOntoWhite() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(16, 16, QImage::Format_ARGB32);
        image.setColorSpace(QColorSpace::DisplayP3);
        // Fully transparent pixels whose stored RGB is pure red, with one opaque blue column.
        image.fill(qRgba(255, 0, 0, 0));
        for (int y = 0; y < image.height(); ++y)
            image.setPixel(0, y, qRgba(0, 0, 255, 255));

        const QString jpeg = dir.filePath("flat.jpg");
        QVERIFY(writePhoto(image, jpeg, false));
        const QImage flat(jpeg);
        QVERIFY(!flat.isNull());
        QVERIFY(!flat.hasAlphaChannel());
        // Every export is converted to sRGB and carries Qt's own sRGB profile.
        QCOMPARE(flat.colorSpace(), QColorSpace(QColorSpace::SRgb));
        QCOMPARE(flat.colorSpace().iccProfile(), QColorSpace(QColorSpace::SRgb).iccProfile());
        const QColor transparent = flat.pixelColor(12, 8);
        QVERIFY2(transparent.red() > 240 && transparent.green() > 240 && transparent.blue() > 240,
                 qPrintable(transparent.name()));
        const QColor opaque = flat.pixelColor(0, 8);
        QVERIFY2(opaque.blue() > 200 && opaque.red() < 60, qPrintable(opaque.name()));

        const QString png = dir.filePath("alpha.png");
        QVERIFY(writePhoto(image, png, false));
        const QImage kept(png);
        QVERIFY(kept.hasAlphaChannel());
        QCOMPARE(qAlpha(kept.pixel(12, 8)), 0);
        QCOMPARE(qAlpha(kept.pixel(0, 8)), 255);
    }

    void exportsCarryQtsSrgbProfileNotTheSources() {
        // A source profile that matches sRGB, with text of its own in the description tag.
        QColorSpace crafted(QColorSpace::SRgb);
        crafted.setDescription("Crafted profile text");
        // The description is stored as ASCII or, in an ICC v4 mluc tag, as UTF-16BE.
        const auto holdsMarker = [](const QByteArray &bytes) {
            QByteArray utf16;
            for (const char c : QByteArray("Crafted"))
                utf16.append('\0').append(c);
            return bytes.contains("Crafted") || bytes.contains(utf16);
        };
        QVERIFY(holdsMarker(crafted.iccProfile()));
        QCOMPARE(crafted, QColorSpace(QColorSpace::SRgb));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString suffix : {"jpg", "png"}) {
            QImage pixels(16, 12, QImage::Format_RGB32);
            pixels.fill(QColor(90, 140, 200));
            pixels.setColorSpace(QColorSpace::fromIccProfile(crafted.iccProfile()));
            const QString source = dir.filePath("crafted." + suffix);
            QVERIFY(pixels.save(source));
            QCOMPARE(QImage(source).colorSpace().iccProfile(), crafted.iccProfile());
            // readPhoto keeps a profile that already matches sRGB; the export must not.
            QVERIFY(holdsMarker(readPhoto(source).colorSpace().iccProfile()));

            const QString out = dir.filePath("out." + suffix);
            QVERIFY(writePhoto(readPhoto(source), out, false));
            const QImage exported(out);
            QVERIFY(!exported.isNull());
            QCOMPARE(exported.colorSpace().iccProfile(), QColorSpace(QColorSpace::SRgb).iccProfile());
            QFile file(out);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray bytes = file.readAll();
            QVERIFY(!holdsMarker(bytes));
            // The pixels are unchanged by the relabelling.
            const QColor color = exported.pixelColor(8, 6);
            QVERIFY2(std::abs(color.red() - 90) <= 3 && std::abs(color.green() - 140) <= 3 &&
                         std::abs(color.blue() - 200) <= 3,
                     qPrintable(color.name()));
        }
    }

    void importsAvifWithOrientationAndAlpha() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        QTemporaryDir dir;
        const QString path = dir.filePath("photo.AVIF");
        QVERIFY(QFile::copy(fixture, path));

        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(path)});
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.dimensions(), QSize(8, 12));
        const QImage original = backend.originalPreview();
        QCOMPARE(original.pixelColor(3, 2), QColor(16, 112, 208, 128));
        QCOMPARE(original.pixelColor(3, 9), QColor(208, 48, 32));

        const auto output = dir.filePath("edit.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).size(), QSize(8, 12));
        QCOMPARE(QImage(output).pixelColor(3, 2).alpha(), 128);
    }
    // Issue #12: a 16-bit export keeps the levels an 8-bit one bands away, from editing to the file.
    void exportsAtSixteenBitsPerChannel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A smooth 16-bit ramp, edited hard: darkened, then contrast pulls the shadows apart.
        QImage gradient(4096, 8, QImage::Format_RGBX64);
        for (int y = 0; y < gradient.height(); ++y)
            for (int x = 0; x < gradient.width(); ++x)
                gradient.setPixelColor(x, y, QColor::fromRgba64(quint16(x * 16), quint16(x * 8), quint16(x * 4)));
        gradient.setColorSpace(QColorSpace::SRgb);
        Adjustments edits;
        edits.values[Adjustments::Exposure] = -150;
        edits.values[Adjustments::Contrast] = 60;
        edits.values[Adjustments::Clarity] = 30;
        edits.values[Adjustments::Vignette] = -20;
        const auto levels = [](const QImage &image) {
            const QImage deep = image.convertToFormat(QImage::Format_RGBX64);
            QSet<quint16> found;
            const auto *row = reinterpret_cast<const QRgba64 *>(deep.constScanLine(deep.height() / 2));
            for (int x = 0; x < deep.width(); ++x)
                found.insert(row[x].red());
            return found.size();
        };
        const QImage shallow = developPhoto(gradient, edits);
        const QImage deep = developPhoto(gradient, edits, true);
        QCOMPARE(shallow.depth(), 32);
        // Opaque in, opaque format out, so resizing can't leave the alpha below opaque.
        QCOMPARE(deep.format(), QImage::Format_RGBX64);
        QVERIFY(levels(shallow) <= 256);
        QVERIFY2(levels(deep) > 2000, qPrintable(QString::number(levels(deep))));
        // The two depths render the same photo: within two 8-bit levels everywhere.
        const QImage deep8 = deep.convertToFormat(QImage::Format_ARGB32);
        int worst = 0;
        for (int y = 0; y < deep8.height(); ++y)
            for (int x = 0; x < deep8.width(); ++x) {
                const QRgb a = deep8.pixel(x, y), b = shallow.pixel(x, y);
                worst = std::max({worst, qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)),
                                  qAbs(qBlue(a) - qBlue(b))});
            }
        QVERIFY2(worst <= 2, qPrintable(QString::number(worst)));

        ExportOptions options;
        options.highBitDepth = true;
        options.sharpening = 2;
        options.watermark.text = "Photo Lab";
        // PNG and TIFF: 16-bit samples, and the levels survive sharpening, the watermark, and the file.
        QCOMPARE(writeExport(deep, dir.filePath("deep.png"), false, std::nullopt, options), ExportResult::Written);
        const QImage png(dir.filePath("deep.png"));
        QVERIFY(isHighBitDepth(png));
        QVERIFY2(levels(png) > 2000, qPrintable(QString::number(levels(png))));
        QCOMPARE(writeExport(deep, dir.filePath("deep.tif"), false, std::nullopt, options), ExportResult::Written);
        const TiffRead tiff = readTiffWithLibtiff(dir.filePath("deep.tif"));
        QVERIFY(tiff.ok);
        QCOMPARE(tiff.bitsPerSample, 16);
        QCOMPARE(tiff.samplesPerPixel, 3);
        QVERIFY2(levels(QImage(dir.filePath("deep.tif"))) > 2000, "TIFF lost levels");
        // AVIF at 10 bits and JPEG XL at 16, as their own libraries read them.
        QCOMPARE(writeExport(deep, dir.filePath("deep.avif"), false, std::nullopt, options), ExportResult::Written);
        QCOMPARE(readAvifWithLibavif(dir.filePath("deep.avif")).depth, 10);
        const QImage avif = readPhoto(dir.filePath("deep.avif"), true, true);
        QCOMPARE(avif.format(), QImage::Format_RGBX64);
        QVERIFY2(levels(avif) > 256, qPrintable(QString::number(levels(avif))));
        QCOMPARE(readPhoto(dir.filePath("deep.avif")).depth(), 32);
        QCOMPARE(writeExport(deep, dir.filePath("deep.jxl"), false, std::nullopt, options), ExportResult::Written);
        QCOMPARE(readJxlWithLibjxl(dir.filePath("deep.jxl")).depth, 16);
        // JPEG holds 8 bits whatever is asked.
        QCOMPARE(writeExport(deep, dir.filePath("deep.jpg"), false, std::nullopt, options), ExportResult::Written);
        // Scaled down, an opaque photo stays opaque, even in a format with alpha (as a 16-bit RGBA PNG
        // or a deep AVIF reads): no alpha channel in JPEG XL, every alpha full in PNG. 640 x 420 to 333
        // is a ratio where Qt's smooth 64-bit scaling drops alpha below opaque.
        QImage opaque(640, 420, QImage::Format_RGBA64);
        for (int y = 0; y < opaque.height(); ++y)
            for (int x = 0; x < opaque.width(); ++x)
                opaque.setPixelColor(x, y, QColor::fromRgba64(quint16(x * 100), quint16(y * 150), 30000, 65535));
        opaque.setColorSpace(QColorSpace::SRgb);
        const QImage opaqueDeep = developPhoto(opaque, edits, true);
        QCOMPARE(opaqueDeep.format(), QImage::Format_RGBX64);
        ExportOptions smaller = options;
        smaller.longEdge = 333;
        QCOMPARE(writeExport(opaqueDeep, dir.filePath("small.jxl"), false, std::nullopt, smaller),
                 ExportResult::Written);
        const ModernRead smallJxl = readJxlWithLibjxl(dir.filePath("small.jxl"));
        QCOMPARE(smallJxl.depth, 16);
        QVERIFY(!smallJxl.alpha);
        QCOMPARE(writeExport(opaqueDeep, dir.filePath("small.png"), false, std::nullopt, smaller),
                 ExportResult::Written);
        const QImage smallPng = QImage(dir.filePath("small.png")).convertToFormat(QImage::Format_RGBA64);
        QCOMPARE(smallPng.width(), 333);
        int below = 0;
        for (int y = 0; y < smallPng.height(); ++y)
            for (int x = 0; x < smallPng.width(); ++x)
                below += reinterpret_cast<const QRgba64 *>(smallPng.constScanLine(y))[x].alpha() != 65535;
        QCOMPARE(below, 0);
        // A deep AVIF without alpha reads as opaque RGBX64.
        QCOMPARE(writeExport(opaqueDeep, dir.filePath("opaque.avif"), false, std::nullopt, options),
                 ExportResult::Written);
        QCOMPARE(readPhoto(dir.filePath("opaque.avif"), true, true).format(), QImage::Format_RGBX64);

        // Without it, every format writes 8 bits, as before, even from a 16-bit image.
        const ExportOptions plain;
        for (const QString name : {"plain.png", "plain.avif", "plain.jxl"})
            QCOMPARE(writeExport(shallow, dir.filePath(name), false, std::nullopt, plain), ExportResult::Written);
        QCOMPARE(QImage(dir.filePath("plain.png")).depth(), 32);
        QCOMPARE(readAvifWithLibavif(dir.filePath("plain.avif")).depth, 8);
        QCOMPARE(readJxlWithLibjxl(dir.filePath("plain.jxl")).depth, 8);
        QCOMPARE(writeExport(deep, dir.filePath("plain.tif"), false, std::nullopt, plain), ExportResult::Written);
        QCOMPARE(readTiffWithLibtiff(dir.filePath("plain.tif")).bitsPerSample, 8);
        QCOMPARE(writeExport(deep, dir.filePath("plain2.avif"), false, std::nullopt, plain), ExportResult::Written);
        QCOMPARE(readAvifWithLibavif(dir.filePath("plain2.avif")).depth, 8);
        QCOMPARE(writeExport(deep, dir.filePath("plain2.jxl"), false, std::nullopt, plain), ExportResult::Written);
        QCOMPARE(readJxlWithLibjxl(dir.filePath("plain2.jxl")).depth, 8);
        // A 16-bit image to PNG stays 16-bit, as it always did.
        QCOMPARE(writeExport(deep, dir.filePath("plain2.png"), false, std::nullopt, plain), ExportResult::Written);
        QCOMPARE(QImage(dir.filePath("plain2.png")).depth(), 64);

        // A 16-bit image with alpha keeps it, and a TIFF flattens it onto white at 16 bits.
        QImage clear = deep.copy(0, 0, 64, 8).convertToFormat(QImage::Format_RGBA64);
        clear.setPixelColor(5, 5, QColor::fromRgba64(0, 0, 0, 0));
        QCOMPARE(writeExport(clear, dir.filePath("clear.png"), false, std::nullopt, options), ExportResult::Written);
        QCOMPARE(QImage(dir.filePath("clear.png")).pixelColor(5, 5).alpha(), 0);
        QCOMPARE(writeExport(clear, dir.filePath("clear.tif"), false, std::nullopt, options), ExportResult::Written);
        const TiffRead flat = readTiffWithLibtiff(dir.filePath("clear.tif"));
        QCOMPARE(flat.bitsPerSample, 16);
        QCOMPARE(flat.samplesPerPixel, 3);
        QCOMPARE(flat.pixels.pixel(5, 5), qRgb(255, 255, 255));
    }

    // Issue #12: an export in Display P3 or Adobe RGB reads and develops the photo in that profile, so
    // a profile-tagged original keeps colors outside sRGB; the preview still sees them in sRGB.
    void keepsColorsOutsideSrgbInAWiderExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        struct Case { QString name; QColorSpace space; QRgb color; ExportProfile profile; };
        // Each profile's own red or green, outside sRGB, beside a color sRGB holds, and one transparent pixel.
        const Case cases[] = {{"p3.png", QColorSpace(QColorSpace::DisplayP3), qRgb(255, 0, 0), ExportProfile::DisplayP3},
                              {"adobe.png", QColorSpace(QColorSpace::AdobeRgb), qRgb(0, 255, 0), ExportProfile::AdobeRgb}};
        for (const Case &c : cases) {
            QImage source(32, 16, QImage::Format_ARGB32);
            source.fill(c.color);
            for (int y = 0; y < 16; ++y)
                for (int x = 16; x < 32; ++x)
                    source.setPixel(x, y, qRgb(180, 120, 90));
            source.setPixel(31, 15, qRgba(0, 0, 0, 0));
            // Half the profile's own color over nothing: flattened onto white in the profile, its other
            // channels land halfway, where flattening in sRGB first would not.
            source.setPixel(30, 15, qRgba(qRed(c.color), qGreen(c.color), qBlue(c.color), 128));
            source.setColorSpace(c.space);
            const QString path = dir.filePath(c.name);
            QVERIFY(source.save(path));
            QCOMPARE(QImage(path).colorSpace(), c.space);

            // The preview: sRGB, as converting the source shows it, the saturated color clipped.
            const QImage shown = readPhoto(path);
            QCOMPARE(shown.colorSpace(), QColorSpace(QColorSpace::SRgb));
            const QImage expected = source.convertedToColorSpace(QColorSpace::SRgb);
            for (const QPoint point : {QPoint(4, 4), QPoint(20, 4)})
                QCOMPARE(shown.pixel(point), expected.pixel(point));

            // The export in the source's profile: the same numbers come back, nothing clipped.
            const QImage working = readPhoto(path, true, false, c.profile);
            QCOMPARE(working.colorSpace(), workingColorSpace(c.profile));
            Adjustments none;
            ExportOptions options;
            options.colorProfile = int(c.profile);
            const QString out = dir.filePath("out-" + c.name);
            QCOMPARE(writeExport(developPhoto(working, none), out, false, std::nullopt, options), ExportResult::Written);
            const QImage written(out);
            QCOMPARE(written.colorSpace(), c.space);
            for (const QPoint point : {QPoint(4, 4), QPoint(20, 4)}) {
                const QRgb a = written.pixel(point), b = source.pixel(point);
                QVERIFY2(qAbs(qRed(a) - qRed(b)) <= 1 && qAbs(qGreen(a) - qGreen(b)) <= 1 && qAbs(qBlue(a) - qBlue(b)) <= 1,
                         qPrintable(QString("%1 %2 vs %3").arg(c.name).arg(a, 8, 16).arg(b, 8, 16)));
            }
            QCOMPARE(qAlpha(written.pixel(31, 15)), 0);
            // Through sRGB, as before, the saturated color would have been clipped: it is far off.
            const QImage clipped = shown.convertedToColorSpace(c.space);
            const QRgb old = clipped.pixel(4, 4);
            QVERIFY2(qAbs(qRed(old) - qRed(c.color)) + qAbs(qGreen(old) - qGreen(c.color)) +
                         qAbs(qBlue(old) - qBlue(c.color)) > 40,
                     qPrintable(QString::number(old, 16)));
            // A TIFF, which has no alpha, flattens onto white in that profile.
            const QString tif = dir.filePath("out-" + c.name + ".tif");
            QCOMPARE(writeExport(developPhoto(working, none), tif, false, std::nullopt, options), ExportResult::Written);
            QCOMPARE(readTiffWithLibtiff(tif).pixels.pixel(31, 15), qRgb(255, 255, 255));
            {
                const QRgb half = readTiffWithLibtiff(tif).pixels.pixel(30, 15);
                const auto near = [](int value, int wanted) { return qAbs(value - wanted) <= 3; };
                const QRgb wanted = qRgb(qRed(c.color) ? 255 : 0, qGreen(c.color) ? 255 : 0, qBlue(c.color) ? 255 : 0);
                // The full channel stays full; the empty ones come up toward white, in the profile's values.
                QVERIFY2((qRed(wanted) ? qRed(half) == 255 : near(qRed(half), 128)) &&
                             (qGreen(wanted) ? qGreen(half) == 255 : near(qGreen(half), 128)) &&
                             (qBlue(wanted) ? qBlue(half) == 255 : near(qBlue(half), 128)),
                         qPrintable(QString("%1 half %2").arg(c.name).arg(half, 8, 16)));
            }
            QCOMPARE(readTiffWithLibtiff(tif).iccProfile, c.space.iccProfile());
            // An sRGB export of it is what it always was.
            const QString srgb = dir.filePath("srgb-" + c.name);
            QCOMPARE(writeExport(developPhoto(shown, none), srgb, false, std::nullopt, ExportOptions{}),
                     ExportResult::Written);
            QCOMPARE(QImage(srgb).pixel(4, 4), shown.pixel(4, 4));
        }

        // A RAW read for a wider export: the same photo as its sRGB read, converted, where sRGB holds it.
        SyntheticDng synthetic;
        synthetic.width = 128;
        synthetic.height = 64;
        const QString raw = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(raw, synthetic));
        const QImage srgbRaw = readPhoto(raw).convertToFormat(QImage::Format_RGB32);
        const QImage p3Raw = readPhoto(raw, true, false, ExportProfile::DisplayP3);
        QCOMPARE(p3Raw.size(), srgbRaw.size());
        QCOMPARE(p3Raw.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        const QImage back = p3Raw.convertedToColorSpace(QColorSpace::SRgb).convertToFormat(QImage::Format_RGB32);
        // Where the sRGB decode clipped a channel, the wider one holds more; everywhere else they agree.
        int worst = 0, compared = 0, clipped = 0;
        for (int y = 0; y < back.height(); ++y)
            for (int x = 0; x < back.width(); ++x) {
                const QRgb a = back.pixel(x, y), b = srgbRaw.pixel(x, y);
                const auto edge = [](int v) { return v == 0 || v == 255; };
                if (edge(qRed(b)) || edge(qGreen(b)) || edge(qBlue(b))) {
                    ++clipped;
                    continue;
                }
                ++compared;
                worst = std::max({worst, qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))});
            }
        QVERIFY2(compared > 1000, qPrintable(QString::number(compared)));
        // Within 8-bit rounding: one decode is 8-bit, the other 16-bit and converted twice.
        QVERIFY2(worst <= 3, qPrintable(QString("%1 over %2 pixels (%3 clipped)").arg(worst).arg(compared).arg(clipped)));
    }

    // Issue #12: develop treats tones alike in every profile, so a gray edited hard is the same gray in
    // an sRGB, Display P3, or Adobe RGB export; and the review's other cases.
    void wideExportsDevelopTonesAsSrgbDoes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage ramp(256, 4, QImage::Format_RGB32);
        for (int y = 0; y < ramp.height(); ++y)
            for (int x = 0; x < ramp.width(); ++x)
                ramp.setPixel(x, y, qRgb(x, x, x));
        ramp.setColorSpace(QColorSpace::SRgb);
        const QString source = dir.filePath("ramp.png");
        QVERIFY(ramp.save(source));
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 100;
        edits.values[Adjustments::Shadows] = 60;
        edits.values[Adjustments::Contrast] = 30;
        edits.values[Adjustments::Clarity] = 20;
        const auto exported = [&](ExportProfile profile, bool deep) {
            ExportOptions options;
            options.colorProfile = int(profile);
            options.highBitDepth = deep;
            const QString out = dir.filePath(QString("ramp-%1-%2.png").arg(int(profile)).arg(deep));
            const QImage developed = developPhoto(readPhoto(source, true, deep, profile), edits, deep);
            if (writeExport(developed, out, false, std::nullopt, options) != ExportResult::Written)
                return QImage();
            return QImage(out).convertedToColorSpace(QColorSpace::SRgb).convertToFormat(QImage::Format_RGB32);
        };
        const QImage srgb = exported(ExportProfile::SRgb, false);
        QVERIFY(!srgb.isNull());
        for (const ExportProfile profile : {ExportProfile::DisplayP3, ExportProfile::AdobeRgb}) {
            const QImage wide = exported(profile, false);
            QVERIFY(!wide.isNull());
            int worst = 0;
            for (int x = 0; x < wide.width(); ++x) {
                const QRgb a = wide.pixel(x, 1), b = srgb.pixel(x, 1);
                worst = std::max({worst, qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))});
            }
            // The 8-bit requantizing of a conversion and back.
            QVERIFY2(worst <= 2, qPrintable(QString("profile %1: %2").arg(int(profile)).arg(worst)));
        }
        // A 16-bit wide export of an 8-bit source widens it before converting, so no level is lost.
        Adjustments none;
        ExportOptions deep;
        deep.colorProfile = int(ExportProfile::AdobeRgb);
        deep.highBitDepth = true;
        const QImage read = readPhoto(source, true, true, ExportProfile::AdobeRgb);
        QVERIFY(isHighBitDepth(read));
        QCOMPARE(writeExport(developPhoto(read, none, true), dir.filePath("deep.png"), false, std::nullopt, deep),
                 ExportResult::Written);
        {
            const QImage pixels = QImage(dir.filePath("deep.png")).convertToFormat(QImage::Format_RGBX64);
            QSet<quint16> levels;
            for (int x = 0; x < pixels.width(); ++x)
                levels.insert(reinterpret_cast<const QRgba64 *>(pixels.constScanLine(0))[x].green());
            QCOMPARE(levels.size(), 256);
        }

        // A file's own Display P3 profile, with other bytes than Qt's, is labelled with Qt's on export.
        QImage p3(8, 8, QImage::Format_RGB32);
        p3.fill(qRgb(255, 0, 0));
        QColorSpace ownP3(QColorSpace::DisplayP3);
        ownP3.setDescription("A camera maker's Display P3");
        p3.setColorSpace(ownP3);
        QVERIFY(p3.save(dir.filePath("own.png")));
        QVERIFY(QImage(dir.filePath("own.png")).colorSpace().iccProfile() !=
                QColorSpace(QColorSpace::DisplayP3).iccProfile());
        ExportOptions inP3;
        inP3.colorProfile = int(ExportProfile::DisplayP3);
        QCOMPARE(writeExport(developPhoto(readPhoto(dir.filePath("own.png"), true, false, ExportProfile::DisplayP3), none),
                             dir.filePath("own-out.png"), false, std::nullopt, inP3),
                 ExportResult::Written);
        const QImage ownOut(dir.filePath("own-out.png"));
        QCOMPARE(ownOut.colorSpace().iccProfile(), QColorSpace(QColorSpace::DisplayP3).iccProfile());
        QCOMPARE(ownOut.pixel(4, 4), qRgb(255, 0, 0));

        // A RAW for an 8-bit Adobe RGB export: decoded at 16 bits, written at 8, labelled Adobe RGB.
        SyntheticDng synthetic;
        const QString raw = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(raw, synthetic));
        const QImage adobeRaw = readPhoto(raw, true, false, ExportProfile::AdobeRgb);
        QCOMPARE(adobeRaw.colorSpace(), workingColorSpace(ExportProfile::AdobeRgb));
        ExportOptions inAdobe;
        inAdobe.colorProfile = int(ExportProfile::AdobeRgb);
        QCOMPARE(writeExport(developPhoto(adobeRaw, none), dir.filePath("raw.png"), false, std::nullopt, inAdobe),
                 ExportResult::Written);
        const QImage rawOut(dir.filePath("raw.png"));
        QCOMPARE(rawOut.depth(), 32);
        QCOMPARE(rawOut.colorSpace(), QColorSpace(QColorSpace::AdobeRgb));
    }

    // Issue #244: a small view reads less of a photo. A JPEG decodes scaled while reading, a RAW at half
    // size, or from its embedded preview when asked and the preview is large enough, upright as the RAW.
    void readsReducedPhotos() {
        QTemporaryDir dir;
        std::atomic<int> decodes{0};
        static std::atomic<int> *counter = nullptr;
        counter = &decodes;
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &) { ++*counter; });
        const auto restore = qScopeGuard([previous] { photo_io_testing::setDecodeObserver(previous); });

        // A JPEG: scaled while reading, never below the side asked for, its full size still known.
        QImage gradient(2400, 1600, QImage::Format_RGB32);
        for (int y = 0; y < gradient.height(); ++y)
            for (int x = 0; x < gradient.width(); ++x)
                gradient.setPixel(x, y, qRgb(x * 255 / gradient.width(), y * 255 / gradient.height(), 128));
        const QString jpeg = dir.filePath("large.jpg");
        QVERIFY(gradient.save(jpeg, "JPEG", 95));
        const ReducedPhoto small = readReducedPhoto(jpeg, 136);
        QCOMPARE(small.decode, ReducedDecode::Image);
        QCOMPARE(small.fullSize, QSize(2400, 1600));
        QVERIFY2(small.image.height() >= 136 && small.image.height() < 400, qPrintable(QString::number(small.image.height())));
        QCOMPARE(small.image.colorSpace(), QColorSpace(QColorSpace::SRgb));
        // The same photo as the whole decode, scaled.
        const QImage whole = readPhoto(jpeg).scaled(small.image.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (const QPoint at : {QPoint(10, 10), QPoint(small.image.width() / 2, small.image.height() / 2),
                                QPoint(small.image.width() - 10, small.image.height() - 10)}) {
            const QColor a = small.image.pixelColor(at), b = whole.pixelColor(at);
            QVERIFY2(qAbs(a.red() - b.red()) <= 6 && qAbs(a.green() - b.green()) <= 6,
                     qPrintable(QString("%1 vs %2").arg(a.name(), b.name())));
        }
        // A photo smaller than asked for is decoded whole; one at most twice as large too.
        QCOMPARE(readReducedPhoto(jpeg, 1000).image.size(), QSize(2400, 1600));
        QCOMPARE(decodes.load(), 3);

        // A RAW with an embedded preview (magenta, unlike the develop's ramp of grays).
        SyntheticDng synthetic;
        synthetic.width = 128;
        synthetic.height = 96;
        synthetic.preview = QImage(200, 150, QImage::Format_RGB32);
        synthetic.preview.fill(qRgb(230, 20, 220));
        const QString raw = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(raw, synthetic));
        const auto magenta = [](const QImage &image) {
            const QColor c = image.pixelColor(image.width() / 2, image.height() / 2);
            return c.red() > 200 && c.green() < 60 && c.blue() > 190;
        };
        const ReducedPhoto embedded = readReducedPhoto(raw, 136, true, true);
        QCOMPARE(embedded.decode, ReducedDecode::EmbeddedPreview);
        QCOMPARE(embedded.image.size(), QSize(200, 150));
        QVERIFY(magenta(embedded.image));
        QVERIFY(!embedded.fullSize.isValid());
        // Not asked for: LibRaw's half-size develop, Photo Lab's look.
        const ReducedPhoto developed = readReducedPhoto(raw, 136, true, false);
        QCOMPARE(developed.decode, ReducedDecode::HalfSizeRaw);
        QCOMPARE(developed.image.size(), readPhoto(raw).size() / 2);
        QVERIFY(!magenta(developed.image));
        // A preview smaller than the side asked for isn't used.
        const ReducedPhoto tooSmall = readReducedPhoto(raw, 160, true, true);
        QCOMPARE(tooSmall.decode, ReducedDecode::HalfSizeRaw);
        // Turned as the RAW is: its orientation applies to the preview too.
        synthetic.orientation = 6;
        synthetic.preview = QImage(200, 150, QImage::Format_RGB32);
        synthetic.preview.fill(Qt::white);
        for (int y = 0; y < 30; ++y)
            for (int x = 0; x < 40; ++x)
                synthetic.preview.setPixel(x, y, qRgb(230, 20, 220));
        const QString turned = dir.filePath("turned.dng");
        QVERIFY(writeSyntheticDng(turned, synthetic));
        const ReducedPhoto upright = readReducedPhoto(turned, 136, true, true);
        QCOMPARE(upright.decode, ReducedDecode::EmbeddedPreview);
        QCOMPARE(upright.image.size(), QSize(150, 200));
        QCOMPARE(readPhoto(turned).size(), QSize(96, 128));
        // Orientation 6 turns the photo clockwise: its top left corner goes to the top right.
        QCOMPARE(upright.image.pixelColor(140, 10), QColor(230, 20, 220));
        QCOMPARE(upright.image.pixelColor(10, 10), QColor(Qt::white));
    }

    // Issue #12: a RAW decoded at 16 bits is the same photo as at 8, with more levels.
    void readsRawAtSixteenBits() {
        QTemporaryDir dir;
        const QString source = dir.filePath("camera.dng");
        SyntheticDng synthetic;
        synthetic.width = 256;
        synthetic.height = 64;
        QVERIFY(writeSyntheticDng(source, synthetic));
        const QImage shallow = readPhoto(source);
        const QImage deep = readPhoto(source, true, true);
        QCOMPARE(shallow.depth(), 24);
        QCOMPARE(deep.format(), QImage::Format_RGBX64);
        QCOMPARE(deep.size(), shallow.size());
        QSet<quint16> deepLevels;
        QSet<int> shallowLevels;
        int worst = 0;
        for (int y = 0; y < deep.height(); ++y)
            for (int x = 0; x < deep.width(); ++x) {
                const QRgba64 d = reinterpret_cast<const QRgba64 *>(deep.constScanLine(y))[x];
                const QColor s = shallow.pixelColor(x, y);
                worst = std::max({worst, qAbs(qRound(d.red() / 257.0) - s.red()),
                                  qAbs(qRound(d.green() / 257.0) - s.green()), qAbs(qRound(d.blue() / 257.0) - s.blue())});
                deepLevels.insert(d.green());
                shallowLevels.insert(s.green());
            }
        QVERIFY2(worst <= 1, qPrintable(QString::number(worst)));
        QVERIFY2(deepLevels.size() > shallowLevels.size() * 2,
                 qPrintable(QString("%1 vs %2").arg(deepLevels.size()).arg(shallowLevels.size())));
    }

    void rawDngKeepsTheSensorData() {
        // Two patterns, and black levels that differ by position as well as one shared level.
        SyntheticDng first, second;
        first.black = {60, 64, 64, 68};
        second.width = 66;
        second.height = 50;
        second.pattern = {1, 2, 0, 1};
        second.black = {128, 128, 128, 128};
        const SyntheticDng sources[] = {first, second};
        for (const SyntheticDng &synthetic : sources) {
            QTemporaryDir dir;
            const QString source = dir.filePath("camera.dng"), output = dir.filePath("export.dng");
            QVERIFY(writeSyntheticDng(source, synthetic));
            const QByteArray before = QCryptographicHash::hash(readAll(source), QCryptographicHash::Sha256);
            const QImage developed = readPhoto(source);
            QCOMPARE(developed.size(), QSize(synthetic.width, synthetic.height));
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 25;
            edits.values[Adjustments::Exposure] = -50;
            const RawDngResult result = writeRawDng(source, output, edits, developed.size(), false);
            QCOMPARE(int(result.status), int(RawDngStatus::Written));
            QCOMPARE(result.size, developed.size());

            const DngRead in = readDng(source), out = readDng(output);
            QVERIFY(in.ok && out.ok);
            QCOMPARE(out.visible, in.visible);
            QCOMPARE(out.colors, 3);
            QCOMPARE(out.pattern, in.pattern);
            QCOMPARE(out.black, in.black);
            QCOMPARE(out.maximum, in.maximum);
            QCOMPARE(out.matrix, in.matrix);
            for (int i = 0; i < 3; ++i)
                QVERIFY(qAbs(out.camMul[i] / out.camMul[1] - in.camMul[i] / in.camMul[1]) < 1e-4);
            QCOMPARE(out.visibleSamples, in.visibleSamples);
            QCOMPARE(out.orientation, quint16(1));
            QCOMPARE(out.defaultCrop, QRectF(0, 0, synthetic.width, synthetic.height));
            QCOMPARE(out.software, QString("Photo Lab"));
            // The adjustments are recorded, not applied: it develops as the original does.
            QVERIFY(out.xmp.contains(rawDngXmpNamespace));
            QVERIFY(out.xmp.contains("photolab:contrast=\"25\""));
            QVERIFY(out.xmp.contains("photolab:exposure=\"-50\""));
            QCOMPARE(readPhoto(output), developed);
            QCOMPARE(QCryptographicHash::hash(readAll(source), QCryptographicHash::Sha256), before);
        }
    }

    void rawDngKeepsBlackPatternsAndMargins() {
        SyntheticDng threeColumns;
        threeColumns.blackRows = 1;
        threeColumns.blackColumns = 3;
        threeColumns.blackTable = {60, 90, 120};
        SyntheticDng fourByFour;
        fourByFour.blackRows = 4;
        fourByFour.blackColumns = 4;
        for (int i = 0; i < 16; ++i)
            fourByFour.blackTable << float(50 + 7 * i);
        SyntheticDng margins;
        margins.width = 71;
        margins.height = 53;
        margins.margin = 4;
        margins.black = {60, 64, 64, 68};
        for (const SyntheticDng &synthetic : {threeColumns, fourByFour, margins}) {
            QTemporaryDir dir;
            const QString source = dir.filePath("camera.dng"), output = dir.filePath("export.dng");
            QVERIFY(writeSyntheticDng(source, synthetic));
            const QImage developed = readPhoto(source);
            QVERIFY(!developed.isNull());
            QCOMPARE(int(writeRawDng(source, output, {}, developed.size(), false).status), int(RawDngStatus::Written));
            const DngRead in = readDng(source), out = readDng(output);
            QCOMPARE(out.visible, in.visible);
            QCOMPARE(out.visibleSamples, in.visibleSamples);
            // Developed by LibRaw, every black level was applied where the original's were.
            QCOMPARE(readPhoto(output), developed);
        }
    }

    void rawDngTurnsAndCropsThroughItsTags() {
        struct Case {
            quint16 sourceOrientation;  // LibRaw's flip of the original
            int rotation;               // Photo Lab's, in quarter turns clockwise
            QRect crop;                 // After the rotation
            quint16 orientation;        // Expected in the DNG
            QRectF defaultCrop;         // Expected, on the stored 64 x 48 mosaic
            bool flipHorizontal = false;  // Issue #17: after the rotation
            bool flipVertical = false;
        };
        const Case cases[] = {
            {1, 0, QRect(), 1, QRectF(0, 0, 64, 48)},
            {1, 0, QRect(4, 2, 40, 30), 1, QRectF(4, 2, 40, 30)},
            {1, 1, QRect(2, 4, 30, 40), 6, QRectF(4, 16, 40, 30)},
            {1, 2, QRect(4, 2, 40, 30), 3, QRectF(20, 16, 40, 30)},
            {1, 3, QRect(2, 4, 30, 40), 8, QRectF(20, 2, 40, 30)},
            {6, 0, QRect(2, 4, 30, 40), 6, QRectF(4, 16, 40, 30)},
            {6, 1, QRect(4, 2, 40, 30), 3, QRectF(20, 16, 40, 30)},
            {8, 1, QRect(4, 2, 40, 30), 1, QRectF(4, 2, 40, 30)},
            // Mirrored originals: a mirror and a turn make a transverse or transposed orientation.
            {2, 1, QRect(2, 4, 30, 40), 7, QRectF(20, 16, 40, 30)},
            {2, 0, QRect(), 2, QRectF(0, 0, 64, 48)},
            {5, 3, QRect(), 4, QRectF(0, 0, 64, 48)},
            // Flips (issue #17) are mirrored orientations; the crop is measured after them.
            {1, 0, QRect(), 2, QRectF(0, 0, 64, 48), true, false},
            {1, 0, QRect(4, 2, 40, 30), 2, QRectF(20, 2, 40, 30), true, false},
            {1, 0, QRect(), 4, QRectF(0, 0, 64, 48), false, true},
            {1, 0, QRect(), 3, QRectF(0, 0, 64, 48), true, true},
            {1, 1, QRect(), 5, QRectF(0, 0, 64, 48), true, false},
            {6, 0, QRect(), 5, QRectF(0, 0, 64, 48), true, false},
        };
        for (const Case &c : cases) {
            QTemporaryDir dir;
            const QString source = dir.filePath("camera.dng"), output = dir.filePath("export.dng");
            SyntheticDng synthetic;
            synthetic.orientation = c.sourceOrientation;
            QVERIFY(writeSyntheticDng(source, synthetic));
            const QImage developed = readPhoto(source);
            Adjustments edits;
            edits.rotation = c.rotation;
            edits.crop = c.crop;
            edits.flipHorizontal = c.flipHorizontal;
            edits.flipVertical = c.flipVertical;
            const RawDngResult result = writeRawDng(source, output, edits, developed.size(), false);
            QCOMPARE(int(result.status), int(RawDngStatus::Written));
            const DngRead out = readDng(output);
            QVERIFY(out.ok);
            QCOMPARE(out.orientation, c.orientation);
            QCOMPARE(out.defaultCrop, c.defaultCrop);
            const QSize shown = rotatedSize(developed.size(), c.rotation);
            QCOMPARE(result.size, c.crop.isEmpty() ? shown : c.crop.size());
            // A reader that applies the orientation shows what Photo Lab shows before the crop, and
            // the crop is the same area of it.
            const QImage turned = orientPhoto(developed, edits);
            const QImage read = readPhoto(output);
            QCOMPARE(read, turned);
        }
        // Straighten has no DNG orientation: refused.
        QTemporaryDir dir;
        SyntheticDng synthetic;
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng"), synthetic));
        Adjustments straightened;
        straightened.straighten = 15;
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("export.dng"), straightened,
                                 readPhoto(dir.filePath("camera.dng")).size(), false).status),
                 int(RawDngStatus::Failed));
        QVERIFY(!QFile::exists(dir.filePath("export.dng")));
        // Nor perspective (slice 3).
        for (const auto &[vertical, horizontal] : {std::pair{1, 0}, {0, -1}}) {
            Adjustments tilted;
            tilted.perspectiveVertical = vertical;
            tilted.perspectiveHorizontal = horizontal;
            QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("export.dng"), tilted,
                                     readPhoto(dir.filePath("camera.dng")).size(), false).status),
                     int(RawDngStatus::Failed));
            QVERIFY(!QFile::exists(dir.filePath("export.dng")));
        }
    }

    void rawDngRefusesWhatItCantKeep() {
        QTemporaryDir dir;
        const QString output = dir.filePath("export.dng");
        // Not a RAW: a JPEG, and a file that only has a RAW name.
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(dir.filePath("photo.jpg")));
        QCOMPARE(int(writeRawDng(dir.filePath("photo.jpg"), output, {}, QSize(8, 8), false).status),
                 int(RawDngStatus::NotRaw));
        QVERIFY(write(dir.filePath("fake.nef"), "not a raw file"));
        QCOMPARE(int(writeRawDng(dir.filePath("fake.nef"), output, {}, QSize(8, 8), false).status),
                 int(RawDngStatus::NotRaw));
        // No Bayer mosaic: a linear DNG.
        SyntheticDng linear;
        linear.linear = true;
        QVERIFY(writeSyntheticDng(dir.filePath("linear.dng"), linear));
        QVERIFY(!readPhoto(dir.filePath("linear.dng")).isNull());
        QCOMPARE(int(writeRawDng(dir.filePath("linear.dng"), output, {}, QSize(64, 48), false).status),
                 int(RawDngStatus::NotBayer));
        // A Bayer RAW whose developed size isn't the one the edits were made on.
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng")));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), output, {}, QSize(60, 48), false).status),
                 int(RawDngStatus::NotBayer));
        // A crop outside the photo.
        Adjustments outside;
        outside.crop = QRect(40, 0, 30, 10);
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), output, outside, QSize(64, 48), false).status),
                 int(RawDngStatus::Failed));
        QVERIFY(!QFileInfo::exists(output));
        // An existing destination is kept unless replace.
        QVERIFY(write(output, "keep"));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), output, {}, QSize(64, 48), false).status),
                 int(RawDngStatus::Failed));
        QCOMPARE(readAll(output), QByteArray("keep"));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), output, {}, QSize(64, 48), true).status),
                 int(RawDngStatus::Written));
        QVERIFY(readDng(output).ok);
    }

    // Issue #144, slice 1: reading camera profiles.
    static QMap<quint16, DcpTag> fullDcp() {
        const QList<double> colorMatrixA{1.2, -0.3, -0.1, -0.4, 1.3, 0.1, -0.05, 0.2, 0.6};
        const QList<double> colorMatrixD65{0.9, -0.2, -0.05, -0.35, 1.25, 0.1, -0.08, 0.25, 0.7};
        const QList<double> forward1{0.6, 0.25, 0.1142, 0.25, 0.7, 0.05, 0.02, 0.1, 0.7049};
        const QList<double> forward2{0.65, 0.2, 0.1142, 0.28, 0.67, 0.05, 0.03, 0.09, 0.7049};
        QList<double> map1, map2, look;
        for (int i = 0; i < 4; ++i) {
            map1 << 10.0 * i << 1.0 << 1.0;
            map2 << -10.0 * i << 0.5 << 1.0;
        }
        for (int i = 0; i < 8; ++i)
            look << 0.0 << 1.0 + i * 0.1 << 1.0;
        return {
            {50708, {2, {}, "Test Camera X1"}},
            {50721, {10, colorMatrixA, {}}},
            {50722, {10, colorMatrixD65, {}}},
            {50778, {3, {17}, {}}},
            {50779, {3, {21}, {}}},
            {50936, {2, {}, "Photo Lab test"}},
            {50937, {4, {2, 2, 1}, {}}},
            {50938, {11, map1, {}}},
            {50939, {11, map2, {}}},
            {50940, {11, {0, 0, 0.25, 0.3, 0.75, 0.8, 1, 1}, {}}},
            {50942, {2, {}, "Public domain"}},
            {50964, {10, forward1, {}}},
            {50965, {10, forward2, {}}},
            {50981, {4, {2, 2, 2}, {}}},
            {50982, {11, look, {}}},
            {51108, {4, {1}, {}}},
            {51109, {10, {-0.5}, {}}},
        };
    }

    void dcpReadsItsTags() {
        for (bool bigEndian : {false, true}) {
            const ProfileRead read = readProfile(syntheticDcp(fullDcp(), bigEndian));
            QCOMPARE(int(read.status), int(ProfileStatus::Read));
            QCOMPARE(int(read.kind), int(ProfileKind::Dcp));
            const CameraProfile &profile = read.camera;
            QCOMPARE(profile.name, QString("Photo Lab test"));
            QCOMPARE(profile.cameraModel, QString("Test Camera X1"));
            QCOMPARE(profile.copyright, QString("Public domain"));
            QCOMPARE(profile.illuminant1, 17);
            QCOMPARE(profile.illuminant2, 21);
            QVERIFY(profile.dualIlluminant());
            QCOMPARE(profile.colorMatrix1[1], -0.3);
            QVERIFY(profile.colorMatrix2 && (*profile.colorMatrix2)[8] == 0.7);
            QVERIFY(profile.forwardMatrix1 && (*profile.forwardMatrix1)[8] == 0.7049);
            QVERIFY(profile.forwardMatrix2 && (*profile.forwardMatrix2)[0] == 0.65);
            QCOMPARE(profile.hueSatMap1.hues, 2);
            QCOMPARE(profile.hueSatMap1.saturations, 2);
            QCOMPARE(profile.hueSatMap1.values, 1);
            QVERIFY(!profile.hueSatMap1.srgbValues);
            QCOMPARE(profile.hueSatMap1.entries.size(), 12);
            QCOMPARE(profile.hueSatMap1.entries[9], 30.0f);
            QCOMPARE(profile.hueSatMap2.entries[10], 0.5f);
            QCOMPARE(profile.lookTable.values, 2);
            QVERIFY(profile.lookTable.srgbValues);
            QCOMPARE(profile.lookTable.entries[22], 1.7f);
            QCOMPARE(profile.toneCurve.size(), 4);
            QCOMPARE(profile.toneCurve[1], QPointF(0.25, 0.30000001192092896));
            QCOMPARE(profile.baselineExposureOffset, -0.5);
        }
        // One illuminant: a second matrix, forward matrix, and map without CalibrationIlluminant2 are ignored.
        auto single = fullDcp();
        single.remove(50779);
        const ProfileRead read = readProfile(syntheticDcp(single));
        QCOMPARE(int(read.status), int(ProfileStatus::Read));
        QVERIFY(!read.camera.dualIlluminant());
        QVERIFY(!read.camera.colorMatrix2 && !read.camera.forwardMatrix2 && read.camera.hueSatMap2.isEmpty());
        // Only ColorMatrix1 is needed.
        QCOMPARE(int(readProfile(syntheticDcp({{50721, fullDcp()[50721]}})).status), int(ProfileStatus::Read));
    }

    void dcpRefusesBrokenFiles() {
        const QByteArray good = syntheticDcp(fullDcp());
        // Every truncation is refused, never read past the end.
        for (qsizetype size = 0; size < good.size(); ++size) {
            const ProfileStatus status = readProfile(good.left(size)).status;
            QVERIFY2(status == (size < 4 ? ProfileStatus::NotProfile : ProfileStatus::Malformed),
                     qPrintable(QString::number(size)));
        }
        auto refused = [](QMap<quint16, DcpTag> tags, ProfileStatus expected, const char *what) {
            const ProfileStatus status = readProfile(syntheticDcp(tags)).status;
            QVERIFY2(status == expected, what);
        };
        auto with = [](quint16 tag, DcpTag value) {
            auto tags = fullDcp();
            tags[tag] = value;
            return tags;
        };
        auto without = [](quint16 tag) {
            auto tags = fullDcp();
            tags.remove(tag);
            return tags;
        };
        refused(without(50721), ProfileStatus::Malformed, "no ColorMatrix1");
        refused(with(50721, {10, QList<double>(12, 0.5), {}}), ProfileStatus::Unsupported, "four colors");
        refused(with(50721, {10, QList<double>(8, 0.5), {}}), ProfileStatus::Malformed, "eight values");
        refused(with(50721, {10, {1, 2, 3, 2, 4, 6, 0, 0, 1}, {}}), ProfileStatus::Malformed, "singular");
        refused(with(50721, {10, {1e5, 0, 0, 0, 1, 0, 0, 0, 1}, {}}), ProfileStatus::Malformed, "huge");
        refused(with(50964, {11, QList<double>(9, std::nan("")), {}}), ProfileStatus::Malformed, "not finite");
        refused(with(50937, {4, {2, 2}, {}}), ProfileStatus::Malformed, "two dimensions");
        refused(with(50937, {4, {3, 2, 1}, {}}), ProfileStatus::Malformed, "too few entries");
        refused(with(50937, {4, {2, 1, 1}, {}}), ProfileStatus::Malformed, "one saturation");
        refused(with(50937, {4, {1000, 1000, 1000}, {}}), ProfileStatus::Malformed, "huge table");
        refused(without(50937), ProfileStatus::Malformed, "a map without dimensions");
        refused(with(50938, {11, QList<double>(12, -1), {}}), ProfileStatus::Malformed, "negative scales");
        refused(with(51108, {4, {2}, {}}), ProfileStatus::Malformed, "unknown encoding");
        refused(with(50940, {11, {0, 0, 0.5, 0.5, 0.5, 0.6, 1, 1}, {}}), ProfileStatus::Malformed, "x repeated");
        refused(with(50940, {11, {0, 0, 1, 1.5}, {}}), ProfileStatus::Malformed, "y past 1");
        refused(with(50940, {11, {0, 0, 1}, {}}), ProfileStatus::Malformed, "odd count");
        refused(with(51109, {10, {20}, {}}), ProfileStatus::Malformed, "exposure offset");
        refused(with(50721, {1, QList<double>(100000, 1), {}}), ProfileStatus::Malformed, "a long matrix");
        // DNG 1.6's third illuminant, and an illuminant given by its chromaticity.
        refused(with(52529, {3, {23}, {}}), ProfileStatus::Unsupported, "a third illuminant");
        refused(with(50778, {3, {255}, {}}), ProfileStatus::Unsupported, "illuminant other");
        refused(with(50779, {3, {255}, {}}), ProfileStatus::Unsupported, "second illuminant other");

        // A zero denominator.
        QByteArray zero = syntheticDcp({{50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}});
        const qsizetype data = 8 + 2 + 12 + 4;
        QCOMPARE(zero.size(), data + 72);
        zero[data + 4] = 0;
        zero[data + 5] = 0;
        QCOMPARE(int(readProfile(zero).status), int(ProfileStatus::Malformed));
        // A directory or value offset past the end.
        QByteArray past = good;
        past[7] = char(0x7f);
        QCOMPARE(int(readProfile(past).status), int(ProfileStatus::Malformed));
        past = syntheticDcp({{50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}});
        past[8 + 2 + 8 + 3] = char(0x7f);
        QCOMPARE(int(readProfile(past).status), int(ProfileStatus::Malformed));
        // Text whose offset is past the end.
        past = syntheticDcp({{50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}, {50936, {2, {}, "A long profile name"}}});
        past[8 + 2 + 12 + 8 + 3] = char(0x7f);
        QCOMPARE(int(readProfile(past).status), int(ProfileStatus::Malformed));
        // An entry count past the end.
        past = good;
        past[8] = char(0xff);
        past[9] = char(0x7f);
        QCOMPARE(int(readProfile(past).status), int(ProfileStatus::Malformed));

        QCOMPARE(int(readProfile("not a profile at all").status), int(ProfileStatus::NotProfile));
        QCOMPARE(int(readProfile({}).status), int(ProfileStatus::NotProfile));
        QCOMPARE(int(readProfile(QByteArray("II*\0\x08\0\0\0", 8)).status), int(ProfileStatus::NotProfile));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(int(readProfileFile(dir.filePath("missing.dcp")).status), int(ProfileStatus::Unreadable));
        QFile huge(dir.filePath("huge.dcp"));
        QVERIFY(huge.open(QIODevice::WriteOnly) && huge.write(good) == good.size());
        QVERIFY(huge.resize(maximumProfileBytes + 1));
        huge.close();
        QCOMPARE(int(readProfileFile(huge.fileName()).status), int(ProfileStatus::Unreadable));
        // Read with a limit: a device's size says 0.
        QCOMPARE(int(readProfileFile("/dev/zero").status), int(ProfileStatus::Unreadable));
        QVERIFY(write(dir.filePath("good.dcp"), good));
        QCOMPARE(readProfileFile(dir.filePath("good.dcp")).camera.name, QString("Photo Lab test"));
    }

    void iccProfilesAreRgbOnly() {
        const ProfileRead rgb = readProfile(QColorSpace(QColorSpace::AdobeRgb).iccProfile());
        QCOMPARE(int(rgb.status), int(ProfileStatus::Read));
        QCOMPARE(int(rgb.kind), int(ProfileKind::Icc));
        QCOMPARE(rgb.icc.primaries(), QColorSpace::Primaries::AdobeRgb);
        const QColorSpace gray(QPointF(0.3457, 0.3585), QColorSpace::TransferFunction::SRgb);
        QVERIFY(gray.isValid());
        const ProfileRead grayRead = readProfile(gray.iccProfile());
        QCOMPARE(int(grayRead.status), int(ProfileStatus::Unsupported));
        QCOMPARE(int(grayRead.kind), int(ProfileKind::Icc));
        QByteArray broken = QColorSpace(QColorSpace::SRgb).iccProfile();
        broken.truncate(140);
        QCOMPARE(int(readProfile(broken).status), int(ProfileStatus::Malformed));
    }

    void profileMathFollowsTheDngSpecification() {
        // Weights by inverse temperature between standard light A (2850 K) and D65 (6500 K).
        CameraProfile dual = readProfile(syntheticDcp(fullDcp())).camera;
        QCOMPARE(illuminantWeight(dual, 2850), 1.0);
        QCOMPARE(illuminantWeight(dual, 2000), 1.0);
        QVERIFY(qAbs(illuminantWeight(dual, 6500)) < 1e-12);
        QCOMPARE(illuminantWeight(dual, 20000), 0.0);
        QVERIFY(qAbs(illuminantWeight(dual, 2 / (1 / 2850.0 + 1 / 6500.0)) - 0.5) < 1e-12);
        CameraProfile single;
        single.colorMatrix1 = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        single.illuminant1 = 21;
        QCOMPARE(illuminantWeight(single, 3000), 1.0);
        QVERIFY(qAbs(temperatureFromXy(0.3127, 0.3290) - 6504) < 5);
        // The DNG SDK's temperatures, a fluorescent range's middle.
        const QMap<int, double> temperatures{{1, 5500},  {2, 4150},  {3, 2850},  {4, 5500},  {9, 5500},
                                             {10, 6500}, {11, 7500}, {12, 6400}, {13, 5050}, {14, 4150},
                                             {15, 3525}, {16, 2925}, {17, 2850}, {18, 5500}, {19, 6500},
                                             {20, 5500}, {21, 6500}, {22, 7500}, {23, 5000}, {24, 3200}};
        for (int source = 0; source < 256; ++source)
            QVERIFY2(illuminantTemperature(source) == temperatures.value(source, 0), qPrintable(QString::number(source)));
        QVERIFY(qAbs(temperatureFromXy(0.44757, 0.40745) - 2856) < 5);

        // A color matrix that is sRGB's (D65): a neutral camera white gives sRGB adapted to D50 by Bradford.
        const Matrix3 srgbToXyz{0.4124, 0.3576, 0.1805, 0.2126, 0.7152, 0.0722, 0.0193, 0.1192, 0.9505};
        single.colorMatrix1 = *inverted(srgbToXyz);
        double temperature = 0;
        const auto matrix = cameraToXyzD50(single, {1, 1, 1}, &temperature);
        QVERIFY(matrix);
        QVERIFY(qAbs(temperature - 6504) < 10);
        const Matrix3 srgbD50{0.4361, 0.3851, 0.1431, 0.2225, 0.7169, 0.0606, 0.0139, 0.0971, 0.7142};
        for (int i = 0; i < 9; ++i)
            QVERIFY2(qAbs((*matrix)[i] - srgbD50[i]) < 2e-3, qPrintable(QString::number(i)));
        // Whatever the neutral, it comes out as D50 white.
        const Vec3 neutral{0.45, 1.0, 0.7};
        const Vec3 white = multiply(*cameraToXyzD50(single, neutral), neutral);
        for (int i = 0; i < 3; ++i)
            QVERIFY(qAbs(white[i] - d50White[i]) < 2e-3);
        QVERIFY(!cameraToXyzD50(single, {0, 1, 1}));
        QVERIFY(!cameraToXyzD50(single, {std::numeric_limits<double>::infinity(), 1, 1}));
        // The neutral's scale doesn't matter: it is scaled to a largest channel of 1.
        const auto scaled = cameraToXyzD50(single, {neutral[0] * 5, neutral[1] * 5, neutral[2] * 5});
        for (int i = 0; i < 9; ++i)
            QVERIFY(qAbs((*scaled)[i] - (*cameraToXyzD50(single, neutral))[i]) < 1e-12);
        // A color matrix's scale doesn't matter, however far off 1 it is.
        for (double factor : {0.05, 20.0}) {
            CameraProfile scaledMatrix = single;
            scaledMatrix.forwardMatrix1.reset();
            for (double &value : scaledMatrix.colorMatrix1)
                value *= factor;
            CameraProfile unscaled = single;
            unscaled.forwardMatrix1.reset();
            const auto a = cameraToXyzD50(scaledMatrix, neutral), b = cameraToXyzD50(unscaled, neutral);
            for (int i = 0; i < 9; ++i)
                QVERIFY2(qAbs((*a)[i] - (*b)[i]) < 1e-9, qPrintable(QString("%1 %2").arg(factor).arg(i)));
        }
        // The adaptation takes whites at Y = 1, and clamps each cone's ratio to 0.1 to 10.
        const Vec3 d65White{0.95047, 1, 1.08883};
        const Matrix3 adaptation = bradfordAdaptation(d65White, d50White);
        const Matrix3 scaledWhites = bradfordAdaptation({d65White[0] * 0.05, 0.05, d65White[2] * 0.05}, d50White);
        for (int i = 0; i < 9; ++i)
            QVERIFY(qAbs(adaptation[i] - scaledWhites[i]) < 1e-12);
        const Vec3 mapped = multiply(adaptation, d65White);
        for (int i = 0; i < 3; ++i)
            QVERIFY(qAbs(mapped[i] - d50White[i]) < 1e-9);
        // A white far bluer than any light: its cone ratios clamp, so it maps short of D50.
        const Matrix3 bradford{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
        const Vec3 blue{0.2, 1, 40};
        const Vec3 cones = multiply(bradford, multiply(bradfordAdaptation(blue, d50White), blue));
        const Vec3 fromCones = multiply(bradford, blue), toCones = multiply(bradford, d50White);
        for (int i = 0; i < 3; ++i) {
            const double ratio = std::clamp(std::max(toCones[i], 0.0) / std::max(fromCones[i], 1e-300), 0.1, 10.0);
            QVERIFY2(qAbs(cones[i] - fromCones[i] * ratio) < 1e-9, qPrintable(QString::number(i)));
        }
        QVERIFY(qAbs(cones[2] - toCones[2]) > 0.1);
        // An extreme white is adapted within the DNG SDK's limits, not to a wild matrix.
        for (const Vec3 &white : {Vec3{1, 1e-9, 1}, Vec3{-0.5, 1, 1}, Vec3{0, 0, 0}}) {
            const Matrix3 adapted = bradfordAdaptation(white, d50White);
            for (double value : adapted)
                QVERIFY(std::isfinite(value) && qAbs(value) < 20);
        }

        // A forward matrix is used as given, after dividing out the neutral.
        single.forwardMatrix1 = Matrix3{0.6, 0.25, 0.1142, 0.25, 0.7, 0.05, 0.02, 0.1, 0.7049};
        const auto forward = cameraToXyzD50(single, neutral);
        QVERIFY(forward);
        for (int column = 0; column < 3; ++column)
            for (int row = 0; row < 3; ++row)
                QVERIFY(qAbs((*forward)[row * 3 + column] - (*single.forwardMatrix1)[row * 3 + column] / neutral[column])
                        < 1e-9);

        // Forward matrices are scaled to map white to D50 exactly.
        CameraProfile rounded = single;
        rounded.forwardMatrix1 = Matrix3{0.61, 0.25, 0.1142, 0.25, 0.7, 0.05, 0.02, 0.1, 0.7149};
        const Vec3 roundedWhite = multiply(*cameraToXyzD50(rounded, neutral), neutral);
        const double largest = std::max({neutral[0], neutral[1], neutral[2]});
        for (int i = 0; i < 3; ++i)
            QVERIFY(qAbs(roundedWhite[i] * largest - d50White[i]) < 1e-12);

        // Two forward matrices are blended at the illuminant's weight, each normalized first: near
        // standard light A, nearly the first. The second is stored at half scale.
        {
            const Matrix3 storedSecond = *dual.forwardMatrix2;
            for (double &value : *dual.forwardMatrix2)
                value *= 0.5;
            const Vec3 xyzA{0.44757 / 0.40745, 1, (1 - 0.44757 - 0.40745) / 0.40745};
            const Vec3 cameraWhite = multiply(dual.colorMatrix1, xyzA);
            double found = 0;
            const auto blended = cameraToXyzD50(dual, cameraWhite, &found);
            QVERIFY(blended);
            const double weight = illuminantWeight(dual, found);
            QVERIFY2(weight > 0.95 && weight < 1, qPrintable(QString::number(weight)));
            const double top = std::max({cameraWhite[0], cameraWhite[1], cameraWhite[2]});
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 3; ++column) {
                    const double expected = (weight * (*dual.forwardMatrix1)[row * 3 + column]
                                             + (1 - weight) * storedSecond[row * 3 + column])
                                            / (cameraWhite[column] / top);
                    QVERIFY2(qAbs((*blended)[row * 3 + column] - expected) < 1e-6,
                             qPrintable(QString("%1 %2").arg(row).arg(column)));
                }
        }

        // Two illuminants: the temperature found is the one the interpolated matrix gives for the neutral.
        dual.forwardMatrix1.reset();
        dual.forwardMatrix2.reset();
        const Vec3 xyzA{0.44757 / 0.40745, 1, (1 - 0.44757 - 0.40745) / 0.40745};
        const Vec3 xyzD65{0.3127 / 0.3290, 1, (1 - 0.3127 - 0.3290) / 0.3290};
        const Vec3 xyzMid{(xyzA[0] + xyzD65[0]) / 2, 1, (xyzA[2] + xyzD65[2]) / 2};
        for (const auto &[xyz, expected] : {std::pair{xyzA, 2856.0}, std::pair{xyzD65, 6504.0}, std::pair{xyzMid, 0.0}}) {
            const Vec3 cameraWhite = multiply(expected == 6504.0 ? *dual.colorMatrix2 : dual.colorMatrix1, xyz);
            double found = 0;
            QVERIFY(cameraToXyzD50(dual, cameraWhite, &found));
            const double weight = illuminantWeight(dual, found);
            Matrix3 blended{};
            for (int i = 0; i < 9; ++i)
                blended[i] = weight * dual.colorMatrix1[i] + (1 - weight) * (*dual.colorMatrix2)[i];
            const Vec3 back = multiply(*inverted(blended), cameraWhite);
            const double sum = back[0] + back[1] + back[2];
            QVERIFY2(qAbs(temperatureFromXy(back[0] / sum, back[1] / sum) - found) < 1,
                     qPrintable(QString::number(found)));
            if (expected > 0)
                QVERIFY2(qAbs(found - expected) < 40, qPrintable(QString::number(found)));
            else
                QVERIFY2(found > 2856 && found < 6504, qPrintable(QString::number(found)));
        }
    }

    void hueSatMapsShiftHueSaturationAndValue() {
        auto uniform = [](int hues, int saturations, int values, float shift, float sat, float val) {
            HueSatMap map;
            map.hues = hues;
            map.saturations = saturations;
            map.values = values;
            for (int i = 0; i < hues * saturations * values; ++i)
                map.entries << shift << sat << val;
            return map;
        };
        auto near = [](const Vec3 &a, const Vec3 &b) {
            return qAbs(a[0] - b[0]) < 1e-6 && qAbs(a[1] - b[1]) < 1e-6 && qAbs(a[2] - b[2]) < 1e-6;
        };
        const QList<Vec3> colors{{0.2, 0.5, 0.9}, {1, 0, 0}, {0.3, 0.3, 0.3}, {0, 0, 0}, {0.9, 0.85, 0.1}, {2, 1, 0.5}};
        const HueSatMap identity = uniform(6, 3, 2, 0, 1, 1);
        for (const Vec3 &color : colors) {
            QVERIFY(near(applyHueSatMap(identity, color), color));
            QVERIFY(near(applyHueSatMap({}, color), color));
        }
        QVERIFY(near(applyHueSatMap(uniform(6, 2, 1, 120, 1, 1), {1, 0, 0}), {0, 1, 0}));
        QVERIFY(near(applyHueSatMap(uniform(6, 2, 1, -120, 1, 1), {0.5, 0.2, 0.2}), {0.2, 0.2, 0.5}));
        QVERIFY(near(applyHueSatMap(uniform(6, 2, 1, 0, 0, 1), {0.2, 0.5, 0.9}), {0.9, 0.9, 0.9}));
        QVERIFY(near(applyHueSatMap(uniform(6, 2, 1, 0, 1, 0.5), {0.2, 0.5, 0.9}), {0.1, 0.25, 0.45}));
        QVERIFY(near(applyHueSatMap(uniform(6, 2, 1, 0, 5, 1), {0.6, 0.3, 0.3}), {0.6, 0, 0}));

        // Between entries: red's entry shifts 60 degrees and the others nothing, so a hue halfway to the
        // next entry (30 degrees, orange) shifts by half as much.
        HueSatMap one = uniform(6, 2, 1, 0, 1, 1);
        one.entries[0] = one.entries[3] = 60;
        QVERIFY(near(applyHueSatMap(one, {1, 0, 0}), {1, 1, 0}));
        // Orange (30 degrees) shifts 30 degrees, to yellow; a hue past the next entry doesn't move.
        QVERIFY(near(applyHueSatMap(one, {1, 0.5, 0}), {1, 1, 0}));
        QVERIFY(near(applyHueSatMap(one, {0.5, 1, 0}), {0.5, 1, 0}));
        // Hue wraps: the last entry (magenta, 300 degrees) interpolates toward the first.
        HueSatMap wraps = uniform(6, 2, 1, 0, 1, 1);
        wraps.entries[30] = wraps.entries[33] = 60;
        QVERIFY(near(applyHueSatMap(wraps, {1, 0, 1}), {1, 0, 0}));
        QVERIFY(near(applyHueSatMap(wraps, {1, 0, 0.5}), {1, 0, 0}));

        // A table with values: stored value by value, then hue by hue, saturation fastest; the value
        // looked up through the sRGB curve when encoded. The second value plane scales by 0.5, red's
        // entries of the first plane by 3.
        HueSatMap planes;
        planes.hues = 2;
        planes.saturations = 2;
        planes.values = 3;
        planes.srgbValues = true;
        for (int v = 0; v < 3; ++v)
            for (int h = 0; h < 2; ++h)
                for (int sat = 0; sat < 2; ++sat)
                    planes.entries << 0 << 1 << (v == 1 ? 0.5f : v == 0 && h == 1 ? 3.0f : 1.0f);
        // Encoded 0.5 is exactly the middle plane.
        const double middle = std::pow((0.5 + 0.055) / 1.055, 2.4);
        const Vec3 halved = applyHueSatMap(planes, {middle, middle, middle});
        const double quarter = std::pow((0.25 + 0.055) / 1.055, 2.4);
        QVERIFY2(near(halved, {quarter, quarter, quarter}), qPrintable(QString::number(halved[0])));

        // A pixel that isn't finite is left alone, never indexing outside the table.
        const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
        for (const Vec3 &odd : {Vec3{nan, 0.5, 0.2}, Vec3{inf, 0.5, 0.2}, Vec3{0.1, -inf, 0.2}}) {
            const Vec3 out = applyHueSatMap(planes, odd);
            for (int c = 0; c < 3; ++c)
                QVERIFY(out[c] == odd[c] || (std::isnan(out[c]) && std::isnan(odd[c])));
        }

        // Values in sRGB encoding: a scale of 0.5 halves the encoded value.
        HueSatMap encoded = uniform(2, 2, 2, 0, 1, 0.5);
        encoded.srgbValues = true;
        const Vec3 gray = applyHueSatMap(encoded, {0.2, 0.2, 0.2});
        const double expected = std::pow((0.5 * (1.055 * std::pow(0.2, 1 / 2.4) - 0.055) + 0.055) / 1.055, 2.4);
        QVERIFY(qAbs(gray[0] - expected) < 1e-9);

        // Blending two maps of one shape.
        const HueSatMap blended = blendHueSatMaps(uniform(2, 2, 1, 20, 1, 1), uniform(2, 2, 1, 0, 0.5, 1), 0.25);
        QCOMPARE(blended.entries[0], 5.0f);
        QCOMPARE(blended.entries[1], 0.625f);
        QCOMPARE(blendHueSatMaps(uniform(2, 2, 1, 20, 1, 1), uniform(3, 2, 1, 0, 0.5, 1), 0.25).entries[0], 20.0f);
        QCOMPARE(blendHueSatMaps(uniform(2, 2, 1, 20, 1, 1), {}, 0).entries[0], 20.0f);
    }

    void profileToneCurvesAreMonotone() {
        QCOMPARE(applyProfileToneCurve({}, 0.3), 0.3);
        // A steep start, and a flat stretch, which stays flat.
        const QList<QPointF> flat{{0, 0}, {0.3, 0.5}, {0.6, 0.5}, {1, 1}};
        for (const QList<QPointF> &curve : {QList<QPointF>{{0, 0}, {0.1, 0.4}, {0.5, 0.45}, {1, 1}}, flat}) {
            for (const QPointF &point : curve)
                QVERIFY(qAbs(applyProfileToneCurve(curve, point.x()) - point.y()) < 1e-12);
            double last = 0;
            for (int i = 0; i <= 1000; ++i) {
                const double y = applyProfileToneCurve(curve, i / 1000.0);
                QVERIFY2(y >= last - 1e-12 && y <= 1, qPrintable(QString::number(i)));
                last = y;
            }
        }
        QCOMPARE(applyProfileToneCurve(flat, 0.45), 0.5);
        // Around a peak the curve doesn't overshoot it.
        const QList<QPointF> peak{{0, 0}, {0.5, 1}, {0.7, 0.6}, {1, 0.9}};
        for (int i = 0; i <= 1000; ++i)
            QVERIFY2(applyProfileToneCurve(peak, i / 1000.0) <= 1 + 1e-12, qPrintable(QString::number(i)));
        const QList<QPointF> curve{{0, 0}, {0.1, 0.4}, {0.5, 0.45}, {1, 1}};
        QCOMPARE(applyProfileToneCurve(curve, -1), 0.0);
        QVERIFY(std::isnan(applyProfileToneCurve(curve, std::numeric_limits<double>::quiet_NaN())));
        QCOMPARE(applyProfileToneCurve(curve, 2), 1.0);
    }

    // Issue #144, slice 2: developing a RAW through a camera profile.
    // LibRaw's white-balanced, linear camera RGB for the RAW at path, 0..1, row by row.
    static QList<Vec3> balancedCameraRgb(const QString &path, QSize *size) {
        LibRaw raw;
        raw.imgdata.params.output_color = 0;
        raw.imgdata.params.output_bps = 16;
        raw.imgdata.params.gamm[0] = raw.imgdata.params.gamm[1] = 1.0;
        raw.imgdata.params.no_auto_bright = 1;
        raw.imgdata.params.use_camera_wb = 1;
        if (raw.open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS || raw.unpack() != LIBRAW_SUCCESS
            || raw.dcraw_process() != LIBRAW_SUCCESS)
            return {};
        std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> pixels(raw.dcraw_make_mem_image(),
                                                                                            &LibRaw::dcraw_clear_mem);
        QList<Vec3> values;
        const auto *samples = reinterpret_cast<const quint16 *>(pixels->data);
        for (int i = 0; i < pixels->width * pixels->height; ++i)
            values.append({samples[i * 3] / 65535.0, samples[i * 3 + 1] / 65535.0, samples[i * 3 + 2] / 65535.0});
        *size = QSize(pixels->width, pixels->height);
        return values;
    }
    static double srgbEncoded(double v) {
        v = std::clamp(v, 0.0, 1.0);
        return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    }
    static ProfileRead dcpWithForwardMatrix(const Matrix3 &forward) {
        ProfileRead profile;
        profile.status = ProfileStatus::Read;
        profile.camera.colorMatrix1 = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        profile.camera.illuminant1 = 21;
        profile.camera.forwardMatrix1 = forward;
        return profile;
    }
    // The largest difference between two 16-bit RGB images' channels, after mapping b's channels by order.
    static int largestDifference(const QImage &a, const QImage &b, std::array<int, 3> order = {0, 1, 2}) {
        if (a.size() != b.size())
            return 65536;
        const QImage x = a.convertToFormat(QImage::Format_RGBX64), y = b.convertToFormat(QImage::Format_RGBX64);
        int largest = 0;
        for (int row = 0; row < x.height(); ++row) {
            const auto *p = reinterpret_cast<const QRgba64 *>(x.constScanLine(row));
            const auto *q = reinterpret_cast<const QRgba64 *>(y.constScanLine(row));
            for (int column = 0; column < x.width(); ++column) {
                const int first[3] = {p[column].red(), p[column].green(), p[column].blue()};
                const int second[3] = {q[column].red(), q[column].green(), q[column].blue()};
                for (int c = 0; c < 3; ++c)
                    largest = std::max(largest, std::abs(first[c] - second[order[c]]));
            }
        }
        return largest;
    }

    void rawDevelopsThroughACameraProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SyntheticDng linear;
        linear.linear = true;
        const QString path = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(path, linear));
        QSize size;
        const QList<Vec3> balanced = balancedCameraRgb(path, &size);
        QCOMPARE(size, QSize(64, 48));

        // A forward matrix that is sRGB's, adapted to D50: the balanced camera RGB is taken as linear sRGB.
        const Matrix3 srgbToXyz{0.4124564, 0.3575761, 0.1804375, 0.2126729, 0.7151522, 0.0721750,
                                0.0193339, 0.1191920, 0.9503041};
        const Vec3 d65 = multiply(srgbToXyz, Vec3{1, 1, 1});
        const Matrix3 srgbD50 = multiply(bradfordAdaptation(d65, d50White), srgbToXyz);
        const ProfileRead asSrgb = dcpWithForwardMatrix(srgbD50);
        const QImage developed = readPhoto(path, true, true, ExportProfile::SRgb, &asSrgb);
        QCOMPARE(developed.size(), size);
        QVERIFY(developed.format() == QImage::Format_RGBX64);
        QCOMPARE(developed.colorSpace(), QColorSpace(QColorSpace::SRgb));
        int worst = 0;
        for (int y = 0; y < size.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgba64 *>(developed.constScanLine(y));
            for (int x = 0; x < size.width(); ++x) {
                const Vec3 &camera = balanced[y * size.width() + x];
                const int got[3] = {row[x].red(), row[x].green(), row[x].blue()};
                for (int c = 0; c < 3; ++c)
                    worst = std::max(worst, int(std::abs(got[c] - srgbEncoded(camera[c]) * 65535)));
            }
        }
        // Within an 8-bit level.
        QVERIFY2(worst <= 257, qPrintable(QString::number(worst)));

        // Swapping the forward matrix's red and blue columns swaps red and blue in the result.
        Matrix3 swapped = srgbD50;
        for (int row = 0; row < 3; ++row)
            std::swap(swapped[row * 3], swapped[row * 3 + 2]);
        const ProfileRead swappedProfile = dcpWithForwardMatrix(swapped);
        const QImage swappedImage = readPhoto(path, true, true, ExportProfile::SRgb, &swappedProfile);
        QVERIFY2(largestDifference(swappedImage, developed, {2, 1, 0}) <= 64,
                 qPrintable(QString::number(largestDifference(swappedImage, developed, {2, 1, 0}))));
        QVERIFY(largestDifference(swappedImage, developed) > 10000);

        // Without a forward matrix, the color matrix is inverted and adapted from the camera's white
        // (the inverse of the multipliers it was balanced with) to D50. A color matrix that is sRGB's
        // inverse then gives raw camera RGB, unbalanced, adapted from that white.
        ProfileRead colorOnly;
        colorOnly.status = ProfileStatus::Read;
        colorOnly.camera.colorMatrix1 = *inverted(srgbToXyz);
        colorOnly.camera.illuminant1 = 21;
        LibRaw raw;
        raw.imgdata.params.use_camera_wb = 1;
        QVERIFY(raw.open_file(QFile::encodeName(path).constData()) == LIBRAW_SUCCESS && raw.unpack() == LIBRAW_SUCCESS
                && raw.dcraw_process() == LIBRAW_SUCCESS);
        const Vec3 multipliers{raw.imgdata.color.pre_mul[0], raw.imgdata.color.pre_mul[1], raw.imgdata.color.pre_mul[2]};
        QVERIFY(multipliers[0] > 1.5 * multipliers[1]);  // AsShotNeutral is 0.5, 1, 0.7
        const Vec3 neutral{1 / multipliers[0], 1 / multipliers[1], 1 / multipliers[2]};
        Matrix3 rawToXyz = multiply(bradfordAdaptation(multiply(srgbToXyz, neutral), d50White), srgbToXyz);
        const double scale = multiply(rawToXyz, neutral)[1];
        for (double &value : rawToXyz)
            value /= scale;
        const Matrix3 xyzToSrgb = *inverted(srgbD50);
        const QImage colorDeveloped = readPhoto(path, true, true, ExportProfile::SRgb, &colorOnly);
        worst = 0;
        for (int y = 0; y < size.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgba64 *>(colorDeveloped.constScanLine(y));
            for (int x = 0; x < size.width(); ++x) {
                const Vec3 &camera = balanced[y * size.width() + x];
                const Vec3 unbalanced{camera[0] * neutral[0], camera[1] * neutral[1], camera[2] * neutral[2]};
                const Vec3 rgb = multiply(xyzToSrgb, multiply(rawToXyz, unbalanced));
                const int got[3] = {row[x].red(), row[x].green(), row[x].blue()};
                for (int c = 0; c < 3; ++c)
                    worst = std::max(worst, int(std::abs(got[c] - srgbEncoded(rgb[c]) * 65535)));
            }
        }
        QVERIFY2(worst <= 257, qPrintable(QString::number(worst)));

        // It differs from LibRaw's own matrix, which develops the same photo otherwise.
        QVERIFY(largestDifference(developed, readPhoto(path, true, true)) > 2000);
        // Without a profile, or with one that wasn't read, the photo develops exactly as before.
        ProfileRead unread = asSrgb;
        unread.status = ProfileStatus::Malformed;
        QCOMPARE(readPhoto(path, true, true, ExportProfile::SRgb, &unread), readPhoto(path, true, true));
        QCOMPARE(readPhoto(path, true, false, ExportProfile::SRgb, nullptr), readPhoto(path));

        // At 8 bits, the same to within a level.
        const QImage eight = readPhoto(path, true, false, ExportProfile::SRgb, &asSrgb);
        QCOMPARE(eight.format(), QImage::Format_RGB888);
        QVERIFY(largestDifference(eight, developed) <= 257);

        // An ICC profile of linear sRGB gives the same.
        ProfileRead icc;
        icc.status = ProfileStatus::Read;
        icc.kind = ProfileKind::Icc;
        icc.icc = QColorSpace(QColorSpace::SRgb);
        QVERIFY(largestDifference(readPhoto(path, true, true, ExportProfile::SRgb, &icc), developed) <= 257);

        // A wide read lands in its working space, with the colors the sRGB read has there.
        for (const ExportProfile working : {ExportProfile::DisplayP3, ExportProfile::AdobeRgb}) {
            const QImage wide = readPhoto(path, true, false, working, &asSrgb);
            QCOMPARE(wide.colorSpace(), workingColorSpace(working));
            QVERIFY(wide.format() == QImage::Format_RGBX64);
            const QImage converted = developed.convertedToColorSpace(workingColorSpace(working));
            QVERIFY2(largestDifference(wide, converted) <= 257,
                     qPrintable(QString::number(largestDifference(wide, converted))));
        }

        // A photo that isn't RAW ignores the profile.
        QImage png(8, 8, QImage::Format_RGB32);
        png.fill(QColor(200, 100, 50));
        QVERIFY(png.save(dir.filePath("photo.png")));
        QCOMPARE(readPhoto(dir.filePath("photo.png"), true, false, ExportProfile::SRgb, &asSrgb),
                 readPhoto(dir.filePath("photo.png")));
    }

    void rawProfileMapsAndCurvesApply() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SyntheticDng linear;
        linear.linear = true;
        const QString path = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(path, linear));
        // Camera RGB taken as ProPhoto: a map shifting every hue by 120 degrees gives what a forward
        // matrix rotating the channels does, red to green.
        const Matrix3 proPhotoToXyz = *inverted(xyzD50ToProPhoto());
        ProfileRead mapped = dcpWithForwardMatrix(proPhotoToXyz);
        HueSatMap shift;
        shift.hues = 6;
        shift.saturations = 2;
        shift.values = 1;
        for (int i = 0; i < 12; ++i)
            shift.entries << 120 << 1 << 1;
        mapped.camera.hueSatMap1 = shift;
        const ProfileRead rotated = dcpWithForwardMatrix(multiply(proPhotoToXyz, Matrix3{0, 0, 1, 1, 0, 0, 0, 1, 0}));
        const QImage expected = readPhoto(path, true, true, ExportProfile::SRgb, &rotated);
        const ProfileRead unmapped = dcpWithForwardMatrix(proPhotoToXyz);
        const QImage plain = readPhoto(path, true, true, ExportProfile::SRgb, &unmapped);
        QVERIFY(largestDifference(readPhoto(path, true, true, ExportProfile::SRgb, &mapped), expected) <= 64);
        QVERIFY(largestDifference(plain, expected) > 10000);
        // The look table applies the same way.
        mapped.camera.hueSatMap1 = {};
        mapped.camera.lookTable = shift;
        QVERIFY(largestDifference(readPhoto(path, true, true, ExportProfile::SRgb, &mapped), expected) <= 64);
        // An identity map changes nothing.
        for (qsizetype i = 0; i < shift.entries.size(); i += 3)
            shift.entries[i] = 0;
        mapped.camera.lookTable = shift;
        QVERIFY(largestDifference(readPhoto(path, true, true, ExportProfile::SRgb, &mapped), plain) <= 2);
        // A tone curve darkens it.
        mapped.camera.lookTable = {};
        mapped.camera.toneCurve = {{0, 0}, {0.5, 0.25}, {1, 1}};
        const QImage toned = readPhoto(path, true, true, ExportProfile::SRgb, &mapped);
        QVERIFY(largestDifference(toned, plain) > 1000);
        QVERIFY(toned.convertToFormat(QImage::Format_Grayscale16).pixelColor(20, 20).lightness()
                < plain.convertToFormat(QImage::Format_Grayscale16).pixelColor(20, 20).lightness());
    }

    void profileTransformKeepsWhiteAtOne() {
        // Whatever the multipliers' scale, a balanced white of 1 comes out with Y = 1.
        CameraProfile profile;
        profile.colorMatrix1 = {1.2, -0.3, -0.1, -0.4, 1.3, 0.1, -0.05, 0.2, 0.6};
        profile.illuminant1 = 21;
        for (const Vec3 &balance : {Vec3{2, 1, 1.4}, Vec3{6, 3, 4.2}, Vec3{0.2, 0.1, 0.14}}) {
            const auto transform = ProfileTransform::prepare(profile, balance);
            QVERIFY(transform);
            const Vec3 white = multiply(*inverted(xyzD50ToProPhoto()), (*transform)({1, 1, 1}));
            // Within the rounding of D50's constants, and the pin at 1.
            QVERIFY2(qAbs(white[1] - 1) < 1e-5, qPrintable(QString::number(white[1])));
            for (int i = 0; i < 3; ++i)
                QVERIFY(qAbs(white[i] - d50White[i]) < 1e-3);
        }
        QVERIFY(!ProfileTransform::prepare(profile, {0, 1, 1}));
    }

    // A .cube table of size points a side, each point mapped by f, red varying fastest.
    static QByteArray cubeText(int size, const std::function<std::array<float, 3>(float, float, float)> &f,
                               const QByteArray &header = {}) {
        QByteArray text = "# A test table\r\nTITLE \"Test look\"\r\n" + header +
                          "LUT_3D_SIZE " + QByteArray::number(size) + "\r\n";
        for (int b = 0; b < size; ++b)
            for (int g = 0; g < size; ++g)
                for (int r = 0; r < size; ++r) {
                    const auto out = f(r / float(size - 1), g / float(size - 1), b / float(size - 1));
                    text += QByteArray::number(out[0], 'f', 6) + ' ' + QByteArray::number(out[1], 'f', 6) + ' ' +
                            QByteArray::number(out[2], 'f', 6) + "\r\n";
                }
        return text;
    }

    // Issue #144, slice 4: .cube tables are read as the specification describes them, and anything
    // else is refused with a reason.
    void cubeLutsReadAndRefuse() {
        const auto identity = [](float r, float g, float b) { return std::array<float, 3>{r, g, b}; };
        const CubeRead read = readCube(cubeText(3, identity));
        QCOMPARE(int(read.status), int(CubeStatus::Read));
        QCOMPARE(read.lut.title, QString("Test look"));
        QCOMPARE(read.lut.size, 3);
        QCOMPARE(read.lut.values.size(), 81);
        // Red varies fastest: the second entry is red at its middle point.
        QCOMPARE(read.lut.values[3], 0.5f);
        QCOMPARE(read.lut.values[4], 0.f);
        const CubeRead ranged = readCube(cubeText(2, identity, "DOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 4 1\n"));
        QCOMPARE(int(ranged.status), int(CubeStatus::Read));
        QCOMPARE(ranged.lut.domainMax[1], 4.f);
        const CubeRead inputRange = readCube(cubeText(2, identity, "LUT_3D_INPUT_RANGE -1 2\nLUT_1D_INPUT_RANGE 0 1\n"));
        QCOMPARE(int(inputRange.status), int(CubeStatus::Read));
        for (int c = 0; c < 3; ++c) {
            QCOMPARE(inputRange.lut.domainMin[c], -1.f);
            QCOMPARE(inputRange.lut.domainMax[c], 2.f);
        }
        // What real files carry: a byte order mark, lone-CR or LF endings, tabs, a comment after a
        // row, and a title without its quotes.
        QByteArray variant = "\xEF\xBB\xBF" + cubeText(2, identity);
        QCOMPARE(readCube(variant).lut.title, QString("Test look"));
        variant.replace("\r\n", "\r");
        QCOMPARE(int(readCube(variant).status), int(CubeStatus::Read));
        variant.replace('\r', '\n').replace("1.000000 1.000000 1.000000", "1\t1 1   # white");
        const CubeRead varied = readCube(variant);
        QCOMPARE(int(varied.status), int(CubeStatus::Read));
        QCOMPARE(varied.lut.values.last(), 1.f);
        // A comment after a keyword, and one longer than any line read.
        const CubeRead commented = readCube("# " + QByteArray(10000, 'c') + "\n" +
                                            cubeText(2, identity).replace("LUT_3D_SIZE 2", "LUT_3D_SIZE 2 # two points"));
        QCOMPARE(int(commented.status), int(CubeStatus::Read));
        QCOMPARE(commented.lut.size, 2);
        // A row may start with a sign.
        QCOMPARE(int(readCube(cubeText(2, identity).replace("0.000000 0.000000 0.000000", "+0 -0 +0.0")).status),
                 int(CubeStatus::Read));
        const CubeRead bare = readCube(cubeText(2, identity).replace("TITLE \"Test look\"", "TITLE Bare  title"));
        QCOMPARE(int(bare.status), int(CubeStatus::Read));
        QCOMPARE(bare.lut.title, QString("Bare title"));
        QCOMPARE(readCube(cubeText(2, identity).replace("TITLE \"Test look\"", "TITLE \"Open quote")).lut.title,
                 QString("Open quote"));
        QCOMPARE(readCube(cubeText(2, identity).replace("Test look", QByteArray(199, 'a') + "\xF0\x9F\x8E\x9E" + "b")).lut.title.size(),
                 199);

        const auto status = [](const QByteArray &bytes) { return int(readCube(bytes).status); };
        QCOMPARE(status({}), int(CubeStatus::NotCube));
        QCOMPARE(status("Hello, world\n"), int(CubeStatus::NotCube));
        QCOMPARE(status(QByteArray("\x89PNG\r\n\x1a\n", 8)), int(CubeStatus::NotCube));
        QCOMPARE(status("0 0 0\n"), int(CubeStatus::NotCube));
        QCOMPARE(status("LUT_1D_SIZE 4\n0 0 0\n"), int(CubeStatus::Unsupported));
        QCOMPARE(status("LUT_3D_SIZE 130\n"), int(CubeStatus::Unsupported));
        QCOMPARE(status("LUT_3D_SIZE 1\n0 0 0\n"), int(CubeStatus::Malformed));
        // A whole table can't make a size of 2.5 into 2.
        QCOMPARE(status(cubeText(2, identity).replace("LUT_3D_SIZE 2", "LUT_3D_SIZE 2.5")), int(CubeStatus::Malformed));
        // A keyword with too many values.
        QCOMPARE(status(cubeText(2, identity, "DOMAIN_MIN 0 0 0 5\n")), int(CubeStatus::Malformed));
        QCOMPARE(status("LUT_3D_SIZE 2\nLUT_3D_SIZE 2\n"), int(CubeStatus::Malformed));
        QByteArray good = cubeText(2, identity);
        QCOMPARE(status(good + "1 1 1\n"), int(CubeStatus::Malformed));  // Too many
        QCOMPARE(status(good.left(good.lastIndexOf("1.000000 1.000000 1.000000"))), int(CubeStatus::Malformed));
        QByteArray bad = good;
        bad.replace("1.000000 1.000000 1.000000", "nan 1 1");
        QCOMPARE(status(bad), int(CubeStatus::Malformed));
        for (const QByteArray &value : {QByteArray("inf"), QByteArray("1e7"), QByteArray("-2e6")}) {
            bad = good;
            bad.replace("1.000000 1.000000 1.000000", value + " 1 1");
            QVERIFY2(status(bad) == int(CubeStatus::Malformed), value.constData());
        }
        bad = good;
        bad.replace("1.000000 1.000000 1.000000", "1 1");
        QCOMPARE(status(bad), int(CubeStatus::Malformed));
        QCOMPARE(status(good + "DOMAIN_MIN 0 0 0\n"), int(CubeStatus::Malformed));  // A keyword after the table
        QCOMPARE(status(cubeText(2, identity, "DOMAIN_MIN 1 0 0\nDOMAIN_MAX 1 1 1\n")), int(CubeStatus::Malformed));
        // A line far longer than any keyword or row is refused before it is split up.
        QCOMPARE(status("LUT_3D_SIZE 2\n" + QByteArray(5000, '1')), int(CubeStatus::Malformed));
        // Before anything names it a .cube file, it isn't one.
        QCOMPARE(status("TITLE \"" + QByteArray(5000, 'a') + "\"\nLUT_3D_SIZE 2\n"), int(CubeStatus::NotCube));
        QCOMPARE(status(cubeText(2, identity).replace("0.000000 0.000000 0.000000", "0 0 0 0")), int(CubeStatus::Malformed));
        QCOMPARE(status(QByteArray(maximumCubeBytes + 1, ' ')), int(CubeStatus::Unreadable));
    }

    // A look maps colors through the table by tetrahedral interpolation, mixed by its amount.
    void cubeLooksApplyWithAnAmount() {
        // Exact on the identity, between and on the points.
        const CubeLut identity = readCube(cubeText(5, [](float r, float g, float b) {
            return std::array<float, 3>{r, g, b};
        })).lut;
        for (const std::array<float, 3> rgb : {std::array<float, 3>{0.1f, 0.6f, 0.95f}, {0.25f, 0.5f, 1}, {0, 0, 0}}) {
            const auto out = sampleCube(identity, rgb);
            for (int c = 0; c < 3; ++c)
                QVERIFY2(qAbs(out[c] - rgb[c]) < 1e-6, qPrintable(QString::number(out[c])));
        }
        // Off the points of a table with arbitrary corners, a gray stays on the line between the
        // black and white points: the property tetrahedral interpolation has and trilinear lacks.
        CubeLut skewed = readCube(cubeText(2, [](float r, float g, float b) {
            return std::array<float, 3>{0.1f + 0.8f * r * r + 0.05f * b, 0.1f + 0.8f * g * b, 0.1f + 0.8f * b + 0.05f * g * r};
        })).lut;
        const auto black = sampleCube(skewed, {0, 0, 0}), white = sampleCube(skewed, {1, 1, 1});
        const auto gray = sampleCube(skewed, {0.3f, 0.3f, 0.3f});
        for (int c = 0; c < 3; ++c)
            QVERIFY(qAbs(gray[c] - (black[c] + 0.3f * (white[c] - black[c]))) < 1e-6);
        // Each of the six tetrahedra, against the formula for its ordering.
        CubeLut corners;
        corners.size = 2;
        for (int i = 0; i < 24; ++i)
            corners.values << float((i * 7919) % 101) / 100.f;
        const auto corner = [&](int r, int g, int b, int c) { return corners.values[((b * 2 + g) * 2 + r) * 3 + c]; };
        for (const std::array<float, 3> p : {std::array<float, 3>{0.7f, 0.4f, 0.2f}, {0.7f, 0.2f, 0.4f}, {0.4f, 0.2f, 0.7f},
                                              {0.2f, 0.4f, 0.7f}, {0.2f, 0.7f, 0.4f}, {0.4f, 0.7f, 0.2f}}) {
            // Walk from black, along the largest fraction's axis, then the next, then to white.
            std::array<int, 3> order{0, 1, 2};
            std::sort(order.begin(), order.end(), [&](int a, int b) { return p[a] > p[b]; });
            std::array<int, 3> at{0, 0, 0};
            std::array<float, 3> expected{};
            for (int c = 0; c < 3; ++c)
                expected[c] = corner(0, 0, 0, c);
            for (int step = 0; step < 3; ++step) {
                std::array<int, 3> next = at;
                next[order[step]] = 1;
                for (int c = 0; c < 3; ++c)
                    expected[c] += p[order[step]] * (corner(next[0], next[1], next[2], c) - corner(at[0], at[1], at[2], c));
                at = next;
            }
            const auto got = sampleCube(corners, p);
            for (int c = 0; c < 3; ++c)
                QVERIFY2(qAbs(got[c] - expected[c]) < 1e-5, qPrintable(QString("%1 %2").arg(got[c]).arg(expected[c])));
        }
        // A domain scales the input; outside it, the input is held at its edge.
        const CubeLut wide = readCube(cubeText(2, [](float r, float g, float b) { return std::array<float, 3>{r, g, b}; },
                                               "DOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n")).lut;
        QCOMPARE(sampleCube(wide, {1, 0.5f, 3})[0], 0.5f);
        QCOMPARE(sampleCube(wide, {1, 0.5f, 3})[2], 1.f);
        QCOMPARE(sampleCube(wide, {std::nanf(""), 0, 0})[0], 0.f);
        QCOMPARE(sampleCube(wide, {std::numeric_limits<float>::infinity(), 0, 0})[0], 1.f);
        // Each channel has its own domain.
        const CubeLut perChannel = readCube(cubeText(2, [](float r, float g, float b) { return std::array<float, 3>{r, g, b}; },
                                                     "DOMAIN_MIN 0 -1 0\nDOMAIN_MAX 2 1 4\n")).lut;
        const auto mapped = sampleCube(perChannel, {1, 0, 1});
        QCOMPARE(mapped[0], 0.5f);
        QCOMPARE(mapped[1], 0.5f);
        QCOMPARE(mapped[2], 0.25f);

        // On images: red and blue swapped at 100, half way at 50, nothing at 0; alpha kept.
        const CubeLut swap = readCube(cubeText(3, [](float r, float g, float b) { return std::array<float, 3>{b, g, r}; })).lut;
        QImage eight(4, 2, QImage::Format_ARGB32);
        eight.fill(QColor(200, 100, 20, 128));
        QImage full = eight, half = eight, none = eight;
        applyLook(full, swap, 100);
        applyLook(half, swap, 50);
        applyLook(none, swap, 0);
        QCOMPARE(full.pixel(1, 1), qRgba(20, 100, 200, 128));
        QCOMPARE(half.pixel(1, 1), qRgba(110, 100, 110, 128));
        QCOMPARE(none, eight);
        // More than 100 is 100.
        QImage over = eight;
        QVERIFY(applyLook(over, swap, 400));
        QCOMPARE(over, full);
        // Other formats, premultiplied ones among them, are refused and left alone.
        QImage premultiplied = eight.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const QImage before = premultiplied;
        QVERIFY(!applyLook(premultiplied, swap, 100));
        QCOMPARE(premultiplied, before);
        QImage deep(3, 3, QImage::Format_RGBA64);
        deep.fill(QColor::fromRgba64(60000, 30000, 1000, 40000));
        applyLook(deep, swap, 100);
        const QRgba64 p = reinterpret_cast<const QRgba64 *>(deep.constScanLine(2))[2];
        QVERIFY(qAbs(int(p.red()) - 1000) <= 1 && qAbs(int(p.blue()) - 60000) <= 1 && qAbs(int(p.green()) - 30000) <= 1);
        QCOMPARE(int(p.alpha()), 40000);
        // Rounded at 16 bits, not cut: half of 1 is 1.
        QImage odd(1, 1, QImage::Format_RGBX64);
        odd.fill(QColor::fromRgba64(1, 0, 0));
        applyLook(odd, swap, 50);
        QCOMPARE(int(reinterpret_cast<const QRgba64 *>(odd.constScanLine(0))[0].red()), 1);
        // Every row of an image of many bands, at both depths.
        for (const auto format : {QImage::Format_RGB32, QImage::Format_RGBA64}) {
            QImage tall(7, 203, format);
            tall.fill(QColor(200, 100, 20));
            applyLook(tall, swap, 100);
            const QImage check = tall.convertToFormat(QImage::Format_RGB32);
            for (int y = 0; y < check.height(); ++y)
                for (int x = 0; x < check.width(); ++x)
                    QVERIFY2(check.pixel(x, y) == qRgb(20, 100, 200), qPrintable(QString("%1,%2").arg(x).arg(y)));
        }
        // A table that leaves 0..1 is clamped back into it.
        const CubeLut bright = readCube(cubeText(2, [](float r, float g, float b) {
            return std::array<float, 3>{r * 2, g - 1, b};
        })).lut;
        QImage clamped(1, 1, QImage::Format_RGB32);
        clamped.fill(QColor(200, 100, 20));
        applyLook(clamped, bright, 100);
        QCOMPARE(clamped.pixel(0, 0), qRgb(255, 0, 20));
    }

    // Issue #144: the camera a profile is matched against is the DNG's UniqueCameraModel, compared
    // ignoring case and spacing; other photos have none.
    void readsTheCameraOfARaw() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SyntheticDng other;
        other.camera = "Othermaker  Mark II";
        QVERIFY(writeSyntheticDng(dir.filePath("a.dng")) && writeSyntheticDng(dir.filePath("b.dng"), other));
        QCOMPARE(rawCameraModel(dir.filePath("a.dng")), QString("Testmaker Bayer 1"));
        QCOMPARE(rawCameraModel(dir.filePath("b.dng")), QString("Othermaker Mark II"));
        QImage png(4, 4, QImage::Format_RGB32);
        png.fill(Qt::gray);
        QVERIFY(png.save(dir.filePath("c.png")));
        QVERIFY(rawCameraModel(dir.filePath("c.png")).isEmpty());
        QVERIFY(rawCameraModel(dir.filePath("absent.dng")).isEmpty());
        QVERIFY(sameCameraModel("Testmaker Bayer 1", "testmaker  bayer1"));
        QVERIFY(!sameCameraModel("Testmaker Bayer 1", "Testmaker Bayer 2"));
        QVERIFY(!sameCameraModel("", "") && !sameCameraModel(" ", " "));
    }

    void profileTransformPinsAndBlends() {
        // Camera RGB taken as ProPhoto: a value past 1 is pinned to 1 before the maps, as the DNG SDK does.
        CameraProfile proPhoto;
        proPhoto.colorMatrix1 = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        proPhoto.illuminant1 = 23;
        proPhoto.forwardMatrix1 = *inverted(xyzD50ToProPhoto());
        const auto pinned = ProfileTransform::prepare(proPhoto, {1, 1, 1});
        QVERIFY(pinned);
        const Vec3 out = (*pinned)({1.8, 0.5, -0.2});
        QVERIFY2(qAbs(out[0] - 1) < 1e-4 && qAbs(out[1] - 0.5) < 1e-4 && qAbs(out[2]) < 1e-4,
                 qPrintable(QString("%1 %2 %3").arg(out[0]).arg(out[1]).arg(out[2])));

        // Two illuminants: the maps are blended at the weight of the illuminant the neutral gives.
        CameraProfile dual = proPhoto;
        dual.colorMatrix1 = {1.2, -0.3, -0.1, -0.4, 1.3, 0.1, -0.05, 0.2, 0.6};
        dual.illuminant1 = 17;
        dual.colorMatrix2 = Matrix3{0.9, -0.2, -0.05, -0.35, 1.25, 0.1, -0.08, 0.25, 0.7};
        dual.illuminant2 = 21;
        dual.forwardMatrix2 = dual.forwardMatrix1;
        auto uniform = [](float shift) {
            HueSatMap map;
            map.hues = 6;
            map.saturations = 2;
            map.values = 1;
            for (int i = 0; i < 12; ++i)
                map.entries << shift << 1 << 1;
            return map;
        };
        dual.hueSatMap1 = uniform(60);
        dual.hueSatMap2 = uniform(0);
        const Vec3 xyzMid{(0.44757 / 0.40745 + 0.3127 / 0.3290) / 2, 1,
                          ((1 - 0.44757 - 0.40745) / 0.40745 + (1 - 0.3127 - 0.3290) / 0.3290) / 2};
        Matrix3 middle{};
        for (int i = 0; i < 9; ++i)
            middle[i] = (dual.colorMatrix1[i] + (*dual.colorMatrix2)[i]) / 2;
        const Vec3 neutral = multiply(middle, xyzMid);
        const auto blended = ProfileTransform::prepare(dual, {1 / neutral[0], 1 / neutral[1], 1 / neutral[2]});
        QVERIFY(blended);
        const double weight = illuminantWeight(dual, blended->temperature());
        QVERIFY2(weight > 0.2 && weight < 0.8, qPrintable(QString::number(weight)));
        CameraProfile expected = proPhoto;
        expected.hueSatMap1 = blendHueSatMaps(dual.hueSatMap1, dual.hueSatMap2, weight);
        const auto reference = ProfileTransform::prepare(expected, {1 / neutral[0], 1 / neutral[1], 1 / neutral[2]});
        const Vec3 color{0.6 * neutral[0] / neutral[1], 0.3, 0.1};
        const Vec3 got = (*blended)(color), want = (*reference)(color);
        for (int i = 0; i < 3; ++i)
            QVERIFY2(qAbs(got[i] - want[i]) < 1e-9, qPrintable(QString::number(i)));
        QVERIFY(qAbs((*blended)(color)[1] - (*ProfileTransform::prepare(proPhoto, {1 / neutral[0], 1 / neutral[1], 1 / neutral[2]}))(color)[1]) > 0.01);
    }

    void profileRgbToneKeepsHue() {
        const QList<QPointF> curve{{0, 0}, {0.5, 0.25}, {1, 1}};
        QCOMPARE(applyProfileRgbTone({}, {0.2, 0.5, 0.7}), (Vec3{0.2, 0.5, 0.7}));
        for (const Vec3 &rgb : {Vec3{0.8, 0.5, 0.2}, Vec3{0.2, 0.5, 0.8}, Vec3{0.5, 0.8, 0.2}, Vec3{0.5, 0.2, 0.8},
                                Vec3{0.8, 0.2, 0.5}, Vec3{0.2, 0.8, 0.5}, Vec3{0.4, 0.4, 0.4}, Vec3{0.6, 0.6, 0.1}}) {
            const Vec3 out = applyProfileRgbTone(curve, rgb);
            const int high = int(std::max_element(rgb.begin(), rgb.end()) - rgb.begin());
            const int low = int(std::min_element(rgb.begin(), rgb.end()) - rgb.begin());
            QVERIFY(qAbs(out[high] - applyProfileToneCurve(curve, rgb[high])) < 1e-12);
            QVERIFY(qAbs(out[low] - applyProfileToneCurve(curve, rgb[low])) < 1e-12);
            // The middle channel keeps its place between them.
            const int middle = 3 - high - low;
            if (high != low && rgb[high] != rgb[low]) {
                const double before = (rgb[middle] - rgb[low]) / (rgb[high] - rgb[low]);
                const double after = (out[middle] - out[low]) / (out[high] - out[low]);
                QVERIFY2(qAbs(before - after) < 1e-12, qPrintable(QString::number(middle)));
            }
        }
    }
    // Issue #18, slice 1: manual lens corrections.
    // A grid of dark lines 60 px apart on white, centered, as a lens without distortion would draw it.
    static double gridScene(double x, double y) {
        const auto line = [](double v) {
            const double d = std::remainder(v, 60.0);
            return std::exp(-d * d / (2 * 1.2 * 1.2));
        };
        return 1 - 0.8 * std::max(line(x), line(y));
    }

    // The grid as a lens with distortion a draws it: the scene point at radius r (in half diagonals)
    // lands at scale * r * (1 - a r^2), the model the correction inverts, with the scale that keeps a
    // pincushion-corrected frame filled.
    static QImage distortedGrid(QSize size, double a) {
        QImage image(size, QImage::Format_ARGB32);
        const double cx = size.width() / 2.0, cy = size.height() / 2.0, half = 0.5 * std::hypot(size.width(), size.height());
        const double scale = 1 / std::max(1.0, 1 - a);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double dx = x + 0.5 - cx, dy = y + 0.5 - cy, rd = std::hypot(dx, dy) / half;
                // Newton's method for the scene radius r with scale * r * (1 - a r^2) = rd.
                double r = rd;
                for (int i = 0; i < 20; ++i)
                    r -= (scale * r * (1 - a * r * r) - rd) / (scale * (1 - 3 * a * r * r));
                const double k = rd > 0 ? r / rd : 1;
                const int v = qRound(255 * gridScene(dx * k, dy * k));
                image.setPixel(x, y, qRgb(v, v, v));
            }
        return image;
    }

    // How far a vertical grid line, near x = cx + offset, strays from a straight line over the middle
    // 80% of the rows: the darkness-weighted center of each row's run of the line, then the largest
    // distance from their least-squares line.
    static double lineStraying(const QImage &image, int offset, int channel = 1) {
        const double cx = image.width() / 2.0;
        std::vector<double> ys, xs;
        for (int y = image.height() / 10; y < image.height() * 9 / 10; ++y) {
            const auto value = [&](int x) {
                const QRgb p = image.pixel(x, y);
                return (channel == 0 ? qRed(p) : channel == 1 ? qGreen(p) : qBlue(p)) / 255.0;
            };
            int darkest = int(cx + offset);
            for (int x = int(cx + offset) - 25; x <= int(cx + offset) + 25; ++x)
                if (value(x) < value(darkest))
                    darkest = x;
            // Rows crossing a horizontal line are dark across the window, and say nothing.
            if (value(darkest - 10) < 0.9 || value(darkest + 10) < 0.9)
                continue;
            double weight = 0, sum = 0;
            for (int x = darkest - 4; x <= darkest + 4; ++x) {
                const double w = std::max(0.0, 1 - value(x) - 0.2);
                weight += w;
                sum += w * (x + 0.5);
            }
            if (weight > 0) {
                ys.push_back(y);
                xs.push_back(sum / weight);
            }
        }
        const double n = double(ys.size());
        const double my = std::accumulate(ys.begin(), ys.end(), 0.0) / n, mx = std::accumulate(xs.begin(), xs.end(), 0.0) / n;
        double syy = 0, sxy = 0;
        for (std::size_t i = 0; i < ys.size(); ++i) {
            syy += (ys[i] - my) * (ys[i] - my);
            sxy += (ys[i] - my) * (xs[i] - mx);
        }
        const double slope = sxy / syy;
        double worst = 0;
        for (std::size_t i = 0; i < ys.size(); ++i)
            worst = std::max(worst, std::abs(xs[i] - (mx + slope * (ys[i] - my))));
        return worst;
    }

    void lensDistortionStraightensAGrid() {
        const QSize size(600, 400);
        for (const int amount : {60, -60}) {
            const double a = amount / 100.0 * 0.15;
            QImage image = distortedGrid(size, a);
            const double before = lineStraying(image, 240);
            Adjustments edits;
            edits.values[Adjustments::LensDistortion] = amount;
            lens::apply(image, edits);
            const double after = lineStraying(image, 240);
            QVERIFY2(before > 2.5, qPrintable(QString("%1: %2 px before").arg(amount).arg(before)));
            QVERIFY2(after < 0.35, qPrintable(QString("%1: %2 px after").arg(amount).arg(after)));
            // The corrected grid is the scene's: its lines are where the undistorted lens draws them.
            double worst = 0;
            for (int y = 40; y < 360; y += 7)
                for (int x = 40; x < 560; x += 7)
                    worst = std::max(worst, std::abs(qGreen(image.pixel(x, y)) - 255 * gridScene(x + 0.5 - 300, y + 0.5 - 200)));
            QVERIFY2(worst < 40, qPrintable(QString("%1: %2 levels off the scene").arg(amount).arg(worst)));
            // A pincushion correction is scaled up so the frame stays filled: a white photo has no
            // dark edge.
            QImage white(size, QImage::Format_ARGB32);
            white.fill(Qt::white);
            lens::apply(white, edits);
            for (int x = 0; x < 600; ++x)
                for (const int y : {0, 399})
                    QCOMPARE(white.pixel(x, y), qRgb(255, 255, 255));
        }
    }

    void lensFringeCorrectionRegistersTheChannels() {
        // A grid whose red is drawn 0.3% larger than its green and blue, as lateral chromatic aberration
        // draws it: red fringes on the outer side of every line, growing toward the corners.
        const QSize size(1200, 800);
        const double cx = 600, cy = 400, s = 1.003;
        QImage image(size, QImage::Format_ARGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
                const int green = qRound(255 * gridScene(dx, dy)), red = qRound(255 * gridScene(dx / s, dy / s));
                image.setPixel(x, y, qRgb(red, green, green));
            }
        // The separation of red and green along the line nearest the right edge, between the middle
        // row's horizontal lines.
        const auto separation = [](const QImage &photo) {
            const auto center = [&](int channel) {
                double weight = 0, sum = 0;
                for (int x = 1140 - 20; x <= 1140 + 20; ++x) {
                    const QRgb p = photo.pixel(x, 430);
                    const double w = std::max(0.0, 1 - (channel == 0 ? qRed(p) : qGreen(p)) / 255.0 - 0.2);
                    weight += w;
                    sum += w * (x + 0.5);
                }
                return sum / weight;
            };
            return std::abs(center(0) - center(1));
        };
        const double before = separation(image);
        Adjustments edits;
        edits.values[Adjustments::FringeRedCyan] = 75;  // A 0.3% scale of red.
        lens::apply(image, edits);
        const double after = separation(image);
        QVERIFY2(before > 1.4, qPrintable(QString("%1 px apart before").arg(before)));
        QVERIFY2(after < 0.15, qPrintable(QString("%1 px apart after").arg(after)));
        // Blue/yellow moves blue alone.
        QImage blue(size, QImage::Format_ARGB32);
        blue.fill(qRgb(200, 200, 200));
        for (int x = 1100; x < 1110; ++x)
            for (int y = 0; y < 800; ++y)
                blue.setPixel(x, y, qRgb(40, 40, 40));
        Adjustments blueEdits;
        blueEdits.values[Adjustments::FringeBlueYellow] = -100;
        QImage moved = blue;
        lens::apply(moved, blueEdits);
        int differentRed = 0, differentBlue = 0;
        for (int x = 1090; x < 1120; ++x) {
            differentRed += qRed(moved.pixel(x, 400)) != qRed(blue.pixel(x, 400));
            differentBlue += qBlue(moved.pixel(x, 400)) != qBlue(blue.pixel(x, 400));
        }
        QCOMPARE(differentRed, 0);
        QVERIFY(differentBlue > 0);
    }

    void lensVignettingEvensAFlatField() {
        // A gray field a stop darker at the corners, falling off with the square of the radius.
        const QSize size(300, 200);
        const double half = 0.5 * std::hypot(300.0, 200.0);
        const auto encode = [](double lit) { return lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055; };
        QImage image(size, QImage::Format_ARGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x) {
                const double r = std::hypot(x + 0.5 - 150, y + 0.5 - 100) / half;
                const int v = qRound(255 * encode(0.4 * std::exp2(-r * r)));
                image.setPixel(x, y, qRgb(v, v, v));
            }
        const auto spread = [](const QImage &photo) {
            int low = 255, high = 0;
            for (int y = 0; y < photo.height(); ++y)
                for (int x = 0; x < photo.width(); ++x) {
                    low = std::min(low, qGreen(photo.pixel(x, y)));
                    high = std::max(high, qGreen(photo.pixel(x, y)));
                }
            return high - low;
        };
        QVERIFY(spread(image) > 40);
        Adjustments edits;
        edits.values[Adjustments::LensVignetting] = 50;  // A stop at the corners.
        QImage corrected = image;
        lens::apply(corrected, edits);
        QVERIFY2(spread(corrected) <= 2, qPrintable(QString::number(spread(corrected))));
        // The center keeps its light; a later midpoint leaves more of the middle alone.
        QCOMPARE(corrected.pixel(150, 100), image.pixel(150, 100));
        edits.values[Adjustments::LensVignettingMidpoint] = 100;
        QImage later = image;
        lens::apply(later, edits);
        QCOMPARE(later.pixel(150 + 80, 100), image.pixel(150 + 80, 100));
        QVERIFY(qGreen(later.pixel(0, 0)) > qGreen(image.pixel(0, 0)));
        // Nothing set, or only the midpoint, changes nothing.
        Adjustments midpointOnly;
        midpointOnly.values[Adjustments::LensVignettingMidpoint] = 40;
        QImage untouched = image;
        lens::apply(untouched, midpointOnly);
        QCOMPARE(untouched, image);
    }

    void lensCorrectionsAgreeAtEveryScale() {
        // A smooth photo developed at full size and at a quarter of it: the preview is the export,
        // smaller, since every correction is measured in half diagonals.
        QImage source(800, 600, QImage::Format_ARGB32);
        for (int y = 0; y < 600; ++y)
            for (int x = 0; x < 800; ++x)
                source.setPixel(x, y, qRgb(128 + int(100 * std::sin(x / 40.0)), 128 + int(100 * std::cos(y / 35.0)),
                                           128 + int(80 * std::sin((x + y) / 50.0))));
        Adjustments edits;
        edits.values[Adjustments::LensDistortion] = -70;
        edits.values[Adjustments::LensVignetting] = 60;
        edits.values[Adjustments::LensVignettingMidpoint] = 30;
        edits.values[Adjustments::FringeRedCyan] = 40;
        edits.values[Adjustments::FringeBlueYellow] = -40;
        edits.rotation = 1;
        const QImage full = developBasePhoto(source, edits)
                                .scaled(150, 200, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage preview = developBasePhoto(source.scaled(200, 150, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), edits);
        QCOMPARE(preview.size(), QSize(150, 200));
        double total = 0;
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 150; ++x) {
                const QRgb a = full.pixel(x, y), b = preview.pixel(x, y);
                total += std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) + std::abs(qBlue(a) - qBlue(b));
            }
        const double mean = total / (150 * 200 * 3);
        QVERIFY2(mean < 1.5, qPrintable(QString::number(mean)));
        // The 16-bit develop matches the 8-bit one.
        const QImage deep = developBasePhoto(source, edits, true).convertToFormat(QImage::Format_ARGB32);
        const QImage shallow = developBasePhoto(source, edits);
        int worst = 0;
        for (int y = 0; y < shallow.height(); y += 3)
            for (int x = 0; x < shallow.width(); x += 3)
                worst = std::max({worst, std::abs(qRed(deep.pixel(x, y)) - qRed(shallow.pixel(x, y))),
                                  std::abs(qGreen(deep.pixel(x, y)) - qGreen(shallow.pixel(x, y)))});
        QVERIFY2(worst <= 3, qPrintable(QString::number(worst)));
    }

    void autoToneAndMixerDontCorrectTheLensTwice() {
        // They're given the photo as shown, already corrected, so the lens settings change nothing.
        QImage shown(120, 80, QImage::Format_ARGB32);
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x)
                shown.setPixel(x, y, qRgb(30 + x, 40 + y, 90));
        Adjustments plain, lensed;
        lensed.values[Adjustments::LensVignetting] = 80;
        lensed.values[Adjustments::LensDistortion] = -60;
        lensed.values[Adjustments::FringeRedCyan] = 50;
        const auto a = autoTone(shown, plain), b = autoTone(shown, lensed);
        QVERIFY(a && b);
        for (const auto control : {Adjustments::Exposure, Adjustments::Highlights, Adjustments::Shadows,
                                   Adjustments::Whites, Adjustments::Blacks})
            QCOMPARE(b->values[control], a->values[control]);
        QCOMPARE(b->values[Adjustments::LensVignetting], 80);
        QCOMPARE(mixerInput(shown, lensed), mixerInput(shown, plain));
    }

    void autoToneAndMixerDontRetouchTwice() {
        // Spots (issue #24) are in the shown photo already, and their places are fractions of the
        // unturned photo, not of this turned and cropped one: the spots change nothing here.
        QImage shown(240, 160, QImage::Format_ARGB32);
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 240; ++x)
                shown.setPixel(x, y, qRgb(20 + x / 2, 30 + y, 200 - x / 2));
        Adjustments plain;
        plain.rotation = 90;
        Adjustments spotted = plain;
        for (int i = 0; i < 30; ++i)
            spotted.spots.push_back(spot(Adjustments::Spot::Clone, {0.1 + 0.025 * i, 0.2 + 0.02 * i},
                                         {0.95, 0.95}, 0.1, 0));
        const auto a = autoTone(shown, plain), b = autoTone(shown, spotted);
        QVERIFY(a && b);
        for (const auto control : autoToneControls)
            QCOMPARE(b->values[control], a->values[control]);
        QCOMPARE(b->spots, spotted.spots);
        QCOMPARE(mixerInput(shown, spotted), mixerInput(shown, plain));
    }

    void lensGroupPastesAndStaysOutOfPresets() {
        const auto &groups = editfields::groups();
        const auto lensGroup = std::find_if(groups.begin(), groups.end(), [](const auto &g) { return QByteArray(g.key) == "lens"; });
        QVERIFY(lensGroup != groups.end());
        QCOMPARE(lensGroup->fields, (QStringList{"lensDistortion", "lensVignetting", "lensVignettingMidpoint",
                                                 "fringeRedCyan", "fringeBlueYellow", "defringePurple",
                                                 "defringePurpleHue", "defringeGreen", "defringeGreenHue",
                                                 "lensProfile"}));
        QVERIFY(!lensGroup->inPresets);
        Adjustments source, target;
        source.values[Adjustments::LensDistortion] = 30;
        source.values[Adjustments::FringeBlueYellow] = -12;
        source.values[Adjustments::Exposure] = 50;
        const auto pasted = editfields::apply(target, QSize(60, 40), source, QSize(60, 40), editfields::fieldsOf({"lens"}));
        QCOMPARE(pasted.values[Adjustments::LensDistortion], 30);
        QCOMPARE(pasted.values[Adjustments::FringeBlueYellow], -12);
        QCOMPARE(pasted.values[Adjustments::Exposure], 0);
    }

    void rawDngRefusesLensWarps() {
        QTemporaryDir dir;
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng")));
        for (const auto control : {Adjustments::LensDistortion, Adjustments::FringeRedCyan, Adjustments::FringeBlueYellow}) {
            Adjustments edits;
            edits.values[control] = 20;
            QVERIFY(!dngKeepsGeometry(edits));
            QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("out.dng"), edits, QSize(64, 48), false).status),
                     int(RawDngStatus::Failed));
            QCOMPARE(int(writeRawDngExport(dir.filePath("camera.dng"), dir.filePath("out.dng"), edits, QSize(64, 48), false,
                                           std::nullopt, nullptr, nullptr)),
                     int(ExportResult::DngWarped));
            QVERIFY(!QFileInfo::exists(dir.filePath("out.dng")));
        }
        // Lens vignetting is only recorded in the XMP, like the other adjustments.
        Adjustments vignetting;
        vignetting.values[Adjustments::LensVignetting] = 40;
        QVERIFY(dngKeepsGeometry(vignetting));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("out.dng"), vignetting, QSize(64, 48), false).status),
                 int(RawDngStatus::Written));
        QVERIFY(readAll(dir.filePath("out.dng")).contains("photolab:lensVignetting=\"40\""));
    }

    // Issue #18, slice 3: Lensfun profiles, from the system's database (the lensfun package). The
    // Canon EF 24-105mm f/4L IS USM's entry has distortion, lateral chromatic aberration, and
    // vignetting: barrel distortion at 24 mm and pincushion at 105 mm.
    static Adjustments::LensProfileChoice canonZoomAt(double focal) {
        return lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF24-105mm f/4L IS USM", focal, 4.0).choice;
    }

    // The grid as the lens draws it: each channel of each photo pixel shows the scene point Lensfun's
    // reverse model of the profile puts there, so the profile's correction should give back the scene.
    static QImage lensDrawnGrid(QSize size, const Adjustments::LensProfileChoice &choice) {
        lfDatabase db;
        if (db.Load() != LF_NO_ERROR)
            return {};
        const lfLens *lens = nullptr;
        for (const lfLens *const *l = db.GetLenses(); l && *l && !lens; ++l)
            if (QByteArray((*l)->Model) == choice.model.toUtf8() && std::abs((*l)->CropFactor - choice.cropFactor) < 0.001)
                lens = *l;
        if (!lens)
            return {};
        lfModifier modifier(lens, float(choice.cameraCropFactor), size.width(), size.height());
        modifier.Initialize(lens, LF_PF_F32, float(choice.focalLength), float(choice.aperture), 1000, 1, lens->Type,
                            LF_MODIFY_DISTORTION | LF_MODIFY_TCA, true);
        QImage image(size, QImage::Format_ARGB32);
        const double cx = size.width() / 2.0, cy = size.height() / 2.0;
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                alignas(16) float scene[6];
                modifier.ApplySubpixelGeometryDistortion(x, y, 1, 1, scene);
                std::array<int, 3> v{};
                for (int c = 0; c < 3; ++c)
                    v[c] = qRound(255 * gridScene(scene[2 * c] + 0.5 - cx, scene[2 * c + 1] + 0.5 - cy));
                image.setPixel(x, y, qRgb(v[0], v[1], v[2]));
            }
        return image;
    }

    // How far apart red and blue draw the vertical line nearest x along row y: the darkness-weighted
    // centers of each channel's run of the line.
    static double redBlueSeparation(const QImage &image, int x, int y) {
        int darkest = x;
        for (int i = x - 30; i <= x + 30; ++i)
            if (qGreen(image.pixel(i, y)) < qGreen(image.pixel(darkest, y)))
                darkest = i;
        const auto center = [&](int channel) {
            double weight = 0, sum = 0;
            for (int i = darkest - 8; i <= darkest + 8; ++i) {
                const QRgb p = image.pixel(i, y);
                const double w = std::max(0.0, 1 - (channel == 0 ? qRed(p) : qBlue(p)) / 255.0 - 0.2);
                weight += w;
                sum += w * (i + 0.5);
            }
            return sum / weight;
        };
        return std::abs(center(0) - center(2));
    }

    void lensProfileStraightensAGridAndRegistersItsColors() {
        QVERIFY2(lensprofile::databaseLoaded(), "These tests need the lensfun package's database");
        const auto choice = canonZoomAt(24);
        QVERIFY(choice.valid());
        QCOMPARE(choice.model, QString("Canon EF 24-105mm f/4L IS USM"));
        const QSize size(1200, 800);
        QImage image = lensDrawnGrid(size, choice);
        QVERIFY(!image.isNull());
        const double before = lineStraying(image, 480 - 12);
        const double separatedBefore = redBlueSeparation(image, 1080 - 12, 430);
        Adjustments edits;
        edits.lensProfile = choice;
        // Near the center this profile enlarges a little, so red, the largest, reaches just past the
        // middle of the top and bottom edges: the photo is enlarged by about 0.1% to stay filled.
        const double scale = lens::Geometry(edits, size).scale();
        QVERIFY2(scale > 0.995 && scale < 1, qPrintable(QString::number(scale)));
        lens::apply(image, edits);
        const double after = lineStraying(image, 480);
        const double separatedAfter = redBlueSeparation(image, 1080, 430);
        QVERIFY2(before > 2.5, qPrintable(QString("%1 px before").arg(before)));
        QVERIFY2(after < 0.2, qPrintable(QString("%1 px after").arg(after)));
        QVERIFY2(separatedBefore > 0.45, qPrintable(QString("%1 px apart before").arg(separatedBefore)));
        QVERIFY2(separatedAfter < 0.15, qPrintable(QString("%1 px apart after").arg(separatedAfter)));
        // The corrected grid is the scene's, so enlarged: each vertical line crosses the rows between
        // the horizontal ones where the scene has it, in every channel.
        double worst = 0;
        for (const int row : {70, 430, 730})
            for (int k = -9; k <= 9; ++k) {
                const double expected = 600 + k * 60 / scale;
                for (int channel = 0; channel < 3; ++channel) {
                    double weight = 0, sum = 0;
                    for (int x = int(expected) - 8; x <= int(expected) + 8; ++x) {
                        const QRgb p = image.pixel(x, row);
                        const int v = channel == 0 ? qRed(p) : channel == 1 ? qGreen(p) : qBlue(p);
                        const double w = std::max(0.0, 1 - v / 255.0 - 0.2);
                        weight += w;
                        sum += w * (x + 0.5);
                    }
                    worst = std::max(worst, std::abs(sum / weight - expected));
                }
            }
        QVERIFY2(worst < 0.2, qPrintable(QString("%1 px off the scene").arg(worst)));
    }

    void lensProfileKeepsTheFrameFilled() {
        // At 105 mm the lens has pincushion distortion: its correction takes the corners from outside
        // the photo unless the photo is enlarged. With the manual sliders on top, in either direction,
        // every channel of every edge pixel still comes from inside.
        const QSize size(900, 600);
        for (const int distortion : {0, -100, 100}) {
            for (const int fringe : {0, 100, -100}) {
                Adjustments edits;
                edits.lensProfile = canonZoomAt(105);
                edits.values[Adjustments::LensDistortion] = distortion;
                edits.values[Adjustments::FringeRedCyan] = fringe;
                edits.values[Adjustments::FringeBlueYellow] = -fringe;
                const lens::Geometry geometry(edits, size);
                QVERIFY(geometry.hasProfile());
                QVERIFY(geometry.scale() <= 1);
                if (!distortion && !fringe)
                    QVERIFY2(geometry.scale() < 0.995, qPrintable(QString::number(geometry.scale())));
                double outside = 0, nearest = 1e9;
                const auto check = [&](int x, int y) {
                    const auto from = geometry.sources(x, y);
                    for (int c = 0; c < 3; ++c) {
                        const double sx = from[2 * c], sy = from[2 * c + 1];
                        outside = std::max({outside, -0.5 - sx, sx - (size.width() - 0.5), -0.5 - sy,
                                            sy - (size.height() - 0.5)});
                        nearest = std::min({nearest, sx + 0.5, size.width() - 0.5 - sx, sy + 0.5, size.height() - 0.5 - sy});
                    }
                };
                for (int x = 0; x < size.width(); ++x) {
                    check(x, 0);
                    check(x, size.height() - 1);
                }
                for (int y = 0; y < size.height(); ++y) {
                    check(0, y);
                    check(size.width() - 1, y);
                }
                const QString label = QString("distortion %1, fringe %2").arg(distortion).arg(fringe);
                QVERIFY2(outside <= 0, qPrintable(label + QString(": %1 px outside").arg(outside)));
                // Not enlarged more than needed: some edge pixel reaches within a pixel of the edge.
                QVERIFY2(geometry.scale() == 1 || nearest < 1.0, qPrintable(label + QString(": %1 px from the edge").arg(nearest)));
            }
        }
    }

    void lensProfileAgreesAtEveryScale() {
        // The preview, developed at a quarter of the size, is the export scaled: Lensfun builds its
        // model for each size, in fractions of it, and the filling scale is found from those. (Lensfun
        // measures from pixel centers, so its fractions differ by about a pixel's worth.)
        QImage source(1600, 1200, QImage::Format_ARGB32);
        for (int y = 0; y < 1200; ++y)
            for (int x = 0; x < 1600; ++x)
                source.setPixel(x, y, qRgb(128 + int(100 * std::sin(x / 60.0)), 128 + int(100 * std::cos(y / 50.0)),
                                           128 + int(80 * std::sin((x + y) / 70.0))));
        for (const double focal : {24.0, 105.0}) {
            Adjustments edits;
            edits.lensProfile = canonZoomAt(focal);
            edits.values[Adjustments::LensDistortion] = -30;
            edits.values[Adjustments::LensVignetting] = 20;
            edits.values[Adjustments::FringeRedCyan] = 30;
            const double fullScale = lens::Geometry(edits, source.size()).scale();
            const double previewScale = lens::Geometry(edits, QSize(400, 300)).scale();
            QVERIFY2(std::abs(fullScale - previewScale) < 1e-3, qPrintable(QString("%1 and %2").arg(fullScale).arg(previewScale)));
            const QImage full = developBasePhoto(source, edits).scaled(400, 300, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            const QImage preview = developBasePhoto(source.scaled(400, 300, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), edits);
            double total = 0;
            for (int y = 0; y < 300; ++y)
                for (int x = 0; x < 400; ++x) {
                    const QRgb a = full.pixel(x, y), b = preview.pixel(x, y);
                    total += std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) + std::abs(qBlue(a) - qBlue(b));
                }
            const double mean = total / (400 * 300 * 3);
            QVERIFY2(mean < 1.5, qPrintable(QString("%1 mm: %2").arg(focal).arg(mean)));
            // And the profile's vignetting brightens the corners, in 16 bits as in 8.
            QImage gray(400, 300, QImage::Format_ARGB32);
            gray.fill(qRgb(100, 100, 100));
            Adjustments falloff;
            falloff.lensProfile = edits.lensProfile;
            const QImage lit = developBasePhoto(gray, falloff), deep = developBasePhoto(gray, falloff, true);
            QVERIFY(qGreen(lit.pixel(2, 2)) > 120);
            QCOMPARE(qGreen(lit.pixel(200, 150)), 100);
            QVERIFY(std::abs(qGreen(deep.convertToFormat(QImage::Format_ARGB32).pixel(2, 2)) - qGreen(lit.pixel(2, 2))) <= 1);
        }
    }

    void lensProfileMatchesThePhotosLens() {
        // One lens by that name: exact. Several, when the best scoring one's name is the photo's lens
        // name with its maker in front (the IS II zoom holds every word of the IS's name too): exact.
        const auto exact = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF50mm f/1.8 II", 50.0, 2.8);
        QCOMPARE(int(exact.quality), int(lensprofile::MatchQuality::Exact));
        QCOMPARE(exact.name, QString("Canon EF 50mm f/1.8 MkII"));
        QCOMPARE(exact.choice.focalLength, 50.0);
        QCOMPARE(exact.choice.aperture, 2.8);
        QCOMPARE(exact.choice.cameraCropFactor, 1.0);
        QVERIFY(lensprofile::available(exact.choice));
        const auto named = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF24-105mm f/4L IS USM", 24.0, 4.0);
        QCOMPARE(int(named.quality), int(lensprofile::MatchQuality::Exact));
        QCOMPARE(named.name, QString("Canon EF 24-105mm f/4L IS USM"));
        // Several names, none the photo's: loose, the best scoring offered.
        const auto loose = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF50mm f/1.8", 50.0, 1.8);
        QCOMPARE(int(loose.quality), int(lensprofile::MatchQuality::Loose));
        QCOMPARE(loose.name, QString("Canon EF 50mm f/1.8 MkII"));
        QVERIFY(!loose.choice.isEmpty());
        // Without the camera in the database, a lens calibrated on two sensor sizes is a guess: loose.
        const auto noCamera = lensprofile::match("Nobody", "Unknown Camera 1", "EF24-105mm f/4L IS USM", 24.0, 4.0);
        QCOMPARE(int(noCamera.quality), int(lensprofile::MatchQuality::Loose));
        // A profile with nothing to correct at the photo's setting isn't offered: this one has only
        // vignetting, which needs the f-number.
        const auto vignettingOnly = lensprofile::match("", "", "Canon Lens FL 135mm F3.5", 135.0, std::nullopt);
        QVERIFY(vignettingOnly.quality != lensprofile::MatchQuality::None);
        QVERIFY(vignettingOnly.correctsNothing);
        QVERIFY(vignettingOnly.choice.isEmpty());
        const auto withAperture = lensprofile::match("", "", "Canon Lens FL 135mm F3.5", 135.0, 5.6);
        QVERIFY(!withAperture.correctsNothing);
        QVERIFY(lensprofile::correctsSomething(withAperture.choice));
        // A crop camera's profile is evaluated at its crop factor.
        const auto crop = lensprofile::match("Canon", "Canon EOS 80D", "EF-S18-55mm f/3.5-5.6 IS STM", 18.0, 3.5);
        QCOMPARE(int(crop.quality), int(lensprofile::MatchQuality::Exact));
        QVERIFY(crop.choice.cameraCropFactor > 1.5 && crop.choice.cameraCropFactor < 1.7);
        // Unknown and missing lenses have none; Lensfun's looser search, which would offer an
        // unrelated 50 mm lens here, isn't used.
        QCOMPARE(int(lensprofile::match("Canon", "Canon EOS 5D Mark II", "Some Unknown 50mm f/1.8", 50.0, 1.8).quality),
                 int(lensprofile::MatchQuality::None));
        QCOMPARE(int(lensprofile::match("Canon", "Canon EOS 5D Mark II", "", 50.0, 1.8).quality),
                 int(lensprofile::MatchQuality::None));
        // A match without a focal length can't be evaluated, so there is nothing to apply; without an
        // aperture there is no vignetting.
        const auto unfocused = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF50mm f/1.8 II", std::nullopt, 2.8);
        QCOMPARE(int(unfocused.quality), int(lensprofile::MatchQuality::Exact));
        QVERIFY(unfocused.choice.isEmpty());
        const auto dark = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF50mm f/1.8 II", 50.0, std::nullopt);
        QCOMPARE(dark.choice.aperture, 0.0);
        Adjustments noVignetting;
        noVignetting.lensProfile = dark.choice;
        QVERIFY(!lens::Geometry(noVignetting, QSize(60, 40)).correctsVignetting());
    }

    void lensProfileUsesTheCamerasCropFactor() {
        // A full-frame lens on a camera with a 1.6 crop sees only the middle of its image circle,
        // where it distorts less: the correction must be the camera's, not the calibration sensor's.
        auto choice = canonZoomAt(24);
        choice.cameraCropFactor = 1.6;
        QVERIFY(choice.cropFactor == 1.0 && choice.valid());
        const QSize size(1800, 1200);
        const QImage drawn = lensDrawnGrid(size, choice);
        QVERIFY(!drawn.isNull());
        Adjustments edits;
        edits.lensProfile = choice;
        QImage corrected = drawn;
        lens::apply(corrected, edits);
        Adjustments fullFrame = edits;
        fullFrame.lensProfile.cameraCropFactor = choice.cropFactor;
        QImage wrong = drawn;
        lens::apply(wrong, fullFrame);
        const double before = lineStraying(drawn, 720 - 4), after = lineStraying(corrected, 720),
                     mistaken = lineStraying(wrong, 720 + 4);
        QVERIFY2(after < 0.2, qPrintable(QString("%1 px after (%2 before)").arg(after).arg(before)));
        QVERIFY2(mistaken > 4 * after + 0.5, qPrintable(QString("%1 px at the sensor's crop, %2 at the camera's").arg(mistaken).arg(after)));
    }

    void lensProfileVignettingIsWhereTheLensDrewThePoint() {
        // A flat gray photo through the profile's distortion and vignetting: each pixel is brightened
        // by the falloff where its green came from in the photo, not where it lands.
        const QSize size(1200, 800);
        Adjustments edits;
        edits.lensProfile = canonZoomAt(24);
        QImage gray(size, QImage::Format_ARGB32);
        gray.fill(qRgb(100, 100, 100));
        QImage corrected = gray;
        lens::apply(corrected, edits);
        const TestModifier reference(edits.lensProfile, size, LF_MODIFY_DISTORTION | LF_MODIFY_TCA | LF_MODIFY_VIGNETTING);
        QVERIFY(reference.modifier);
        const double scale = lens::Geometry(edits, size).scale();
        const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        const auto encoded = [](double v) { return 255 * (v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055); };
        int checked = 0;
        for (const QPoint p : {QPoint(3, 3), QPoint(1196, 4), QPoint(6, 795), QPoint(600, 2), QPoint(2, 400)}) {
            const double cx = 600, cy = 400;
            const double qx = cx + (p.x() + 0.5 - cx) * scale - 0.5, qy = cy + (p.y() + 0.5 - cy) * scale - 0.5;
            const auto from = reference.sources(qx, qy);
            const double expected = encoded(std::min(1.0, linear(100 / 255.0) * reference.gain(from[2], from[3])));
            const double atOutput = encoded(std::min(1.0, linear(100 / 255.0) * reference.gain(p.x(), p.y())));
            QVERIFY2(std::abs(qGreen(corrected.pixel(p)) - expected) <= 1.0,
                     qPrintable(QString("(%1, %2): %3, expected %4").arg(p.x()).arg(p.y()).arg(qGreen(corrected.pixel(p))).arg(expected)));
            if (std::abs(expected - atOutput) > 3)
                ++checked;
        }
        // The check can tell the two places apart at the corners.
        QVERIFY2(checked >= 3, qPrintable(QString::number(checked)));
    }

    void lensProfileTakesEachManualFringeThroughIt() {
        // With manual fringes, each channel starts from its own place, and the profile moves that
        // channel from there: red from red's place, not green's.
        const QSize size(1200, 800);
        Adjustments edits;
        edits.lensProfile = canonZoomAt(24);
        edits.values[Adjustments::FringeRedCyan] = 100;
        edits.values[Adjustments::FringeBlueYellow] = -100;
        const lens::Geometry geometry(edits, size);
        const TestModifier reference(edits.lensProfile, size, LF_MODIFY_DISTORTION | LF_MODIFY_TCA);
        QVERIFY(reference.modifier);
        const double cx = 600, cy = 400, s = geometry.scale();
        const std::array<double, 3> fringe{1 + 0.004, 1, 1 - 0.004};
        for (const QPoint p : {QPoint(5, 5), QPoint(1190, 790), QPoint(1100, 60)}) {
            const auto got = geometry.sources(p.x(), p.y());
            const auto place = [&](int c) {
                return reference.sources(cx + (p.x() + 0.5 - cx) * s * fringe[c] - 0.5, cy + (p.y() + 0.5 - cy) * s * fringe[c] - 0.5);
            };
            for (int c = 0; c < 3; ++c) {
                const auto own = place(c);
                QVERIFY2(std::abs(got[2 * c] - own[2 * c]) < 0.01 && std::abs(got[2 * c + 1] - own[2 * c + 1]) < 0.01,
                         qPrintable(QString("channel %1 at (%2, %3)").arg(c).arg(p.x()).arg(p.y())));
            }
            // Green's place would put red over a pixel away.
            const auto green = place(1);
            QVERIFY(std::hypot(got[0] - green[0], got[1] - green[1]) > 1);
        }
    }

    void storedLensProfileRendersWithoutTheDatabase() {
        // The edit holds the profile's numbers (maintainer decision, December 14, 2026): an entry the
        // database no longer lists renders exactly as before, and the numbers, not the name, decide.
        Adjustments listed;
        listed.lensProfile = canonZoomAt(24);
        listed.values[Adjustments::LensDistortion] = 20;
        listed.values[Adjustments::FringeRedCyan] = 30;
        QVERIFY(lensprofile::available(listed.lensProfile));
        Adjustments unlisted = listed;
        unlisted.lensProfile.maker = "Nobody";
        unlisted.lensProfile.model = "Photo Lab Test Lens That Doesn't Exist";
        QVERIFY(unlisted.lensProfile.valid());
        QVERIFY(!lensprofile::available(unlisted.lensProfile));
        QVERIFY(lensprofile::correctsSomething(unlisted.lensProfile));
        QVERIFY(lens::Geometry(unlisted, QSize(60, 40)).hasProfile());
        QImage source(240, 160, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, qRgb((7 * x) % 256, (5 * y) % 256, (x * y) % 256));
        const QImage rendered = developPhoto(source, listed);
        QCOMPARE(developPhoto(source, unlisted), rendered);
        QVERIFY(rendered != developPhoto(source, Adjustments()));
        // Other numbers render otherwise.
        Adjustments other = unlisted;
        other.lensProfile.calibration.distortion[0] += 0.01;
        QVERIFY(other.lensProfile.valid());
        QVERIFY(developPhoto(source, other) != rendered);
        // A profile without numbers is no profile.
        Adjustments bare = listed;
        bare.lensProfile.calibration = {};
        QVERIFY(!bare.lensProfile.valid());
        QVERIFY(!lens::Geometry(bare, QSize(60, 40)).hasProfile());
    }

    void lensProfileStoresTheDatabasesNumbers() {
        // What match stores is what Lensfun interpolates for the entry at the photo's setting.
        const auto choice = canonZoomAt(50);
        const auto &stored = choice.calibration;
        QCOMPARE(stored.lensType, QString("rectilinear"));
        QCOMPARE(stored.aspectRatio, 1.5);
        lfDatabase db;
        QCOMPARE(int(db.Load()), int(LF_NO_ERROR));
        const lfLens *lens = nullptr;
        for (const lfLens *const *l = db.GetLenses(); l && *l && !lens; ++l)
            if (QByteArray((*l)->Model) == choice.model.toUtf8() && std::abs((*l)->CropFactor - choice.cropFactor) < 0.001)
                lens = *l;
        QVERIFY(lens);
        // The entry's crop factor exactly, not rounded: it sets Lensfun's scale.
        QCOMPARE(choice.cropFactor, double(lens->CropFactor));
        lfLensCalibDistortion distortion{};
        QVERIFY(lens->InterpolateDistortion(50, distortion));
        QCOMPARE(stored.distortionModel, QString(distortion.Model == LF_DIST_MODEL_PTLENS ? "ptlens" : distortion.Model == LF_DIST_MODEL_POLY3 ? "poly3" : "poly5"));
        for (std::size_t i = 0; i < stored.distortion.size(); ++i)
            QCOMPARE(stored.distortion[i], double(distortion.Terms[i]));
        lfLensCalibVignetting vignetting{};
        QVERIFY(lens->InterpolateVignetting(50, 4, 1000, vignetting));
        QCOMPARE(stored.vignettingModel, QString("pa"));
        QCOMPARE(stored.vignetting.size(), std::size_t(3));
        for (std::size_t i = 0; i < 3; ++i)
            QCOMPARE(stored.vignetting[i], double(vignetting.Terms[i]));
        QVERIFY(!stored.tcaModel.isEmpty());
        // Without an f-number, no vignetting is stored.
        const auto dark = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF24-105mm f/4L IS USM", 50.0, std::nullopt).choice;
        QVERIFY(dark.calibration.vignettingModel.isEmpty() && dark.calibration.vignetting.empty());
    }

    void lensProfileTakesTheCropFromThe35mmFocalLength() {
        // A camera Lensfun doesn't know: the 35 mm equivalent focal length gives its crop factor,
        // which picks the calibration (the largest crop factor no larger than the camera's) and
        // makes the match exact again. The EF 24-105mm is calibrated full frame and at 1.611.
        const QString camera = "Unknown Camera 1", lens = "EF24-105mm f/4L IS USM";
        const auto apsc = lensprofile::match("Nobody", camera, lens, 24.0, 4.0, 38.0);
        QCOMPARE(int(apsc.quality), int(lensprofile::MatchQuality::Exact));
        QVERIFY2(std::abs(apsc.choice.cropFactor - 1.611) < 0.002, qPrintable(QString::number(apsc.choice.cropFactor)));
        QCOMPARE(apsc.choice.cameraCropFactor, 1.583);
        const auto fullFrame = lensprofile::match("Nobody", camera, lens, 24.0, 4.0, 24.0);
        QCOMPARE(int(fullFrame.quality), int(lensprofile::MatchQuality::Exact));
        QCOMPARE(fullFrame.choice.cropFactor, 1.0);
        QCOMPARE(fullFrame.choice.cameraCropFactor, 1.0);
        // A smaller sensor still takes the largest calibration no larger than it.
        const auto small = lensprofile::match("Nobody", camera, lens, 24.0, 4.0, 65.0);
        QVERIFY(std::abs(small.choice.cropFactor - 1.611) < 0.002);
        QVERIFY(std::abs(small.choice.cameraCropFactor - 65.0 / 24.0) < 0.001);
        // EXIF rounds the 35 mm focal length to a whole mm: 1.6 still takes the 1.611 calibration.
        QVERIFY(std::abs(lensprofile::match("Nobody", camera, lens, 50.0, 4.0, 80.0).choice.cropFactor - 1.611) < 0.002);
        // Without it, as before: a guess, loose.
        const auto guess = lensprofile::match("Nobody", camera, lens, 24.0, 4.0);
        QCOMPARE(int(guess.quality), int(lensprofile::MatchQuality::Loose));
        QCOMPARE(guess.choice.cameraCropFactor, guess.choice.cropFactor);
        // A known camera's own crop factor wins over the 35 mm focal length.
        const auto known = lensprofile::match("Canon", "Canon EOS 5D Mark II", lens, 24.0, 4.0, 38.0);
        QCOMPARE(known.choice.cameraCropFactor, 1.0);
        QCOMPARE(known.choice.cropFactor, 1.0);
        // A measured crop factor no calibration fits, by Lensfun's rule (none on a sensor more than 4%
        // larger than the camera's), is ignored: the guess, loose. A full-frame body with a lens
        // calibrated only on APS-C, and bad EXIF (a 4 mm equivalent of 18 mm).
        const QString apscOnly = "EF-S18-55mm f/3.5-5.6 IS STM";
        for (const double equivalent : {18.0, 4.0}) {
            const auto ignored = lensprofile::match("Nobody", camera, apscOnly, 18.0, 3.5, equivalent);
            QCOMPARE(int(ignored.quality), int(lensprofile::MatchQuality::Loose));
            QVERIFY(!ignored.choice.isEmpty());
            QVERIFY2(ignored.choice.cropFactor > 1.6, qPrintable(QString::number(ignored.choice.cropFactor)));
            QCOMPARE(ignored.choice.cameraCropFactor, std::round(ignored.choice.cropFactor * 1000) / 1000);
            const auto without = lensprofile::match("Nobody", camera, apscOnly, 18.0, 3.5);
            QVERIFY(ignored.choice == without.choice);
            Adjustments edits;
            edits.lensProfile = ignored.choice;
            QVERIFY(lens::Geometry(edits, QSize(600, 400)).scale() > 0.9);
        }
        // Below every calibration of a lens with several: likewise.
        const auto below = lensprofile::match("Nobody", camera, lens, 24.0, 4.0, 12.0);
        QCOMPARE(int(below.quality), int(lensprofile::MatchQuality::Loose));
        QVERIFY(below.choice == guess.choice);
        // Bad EXIF: a matching lens, but numbers out of range.
        const auto bad = lensprofile::match("Canon", "Canon EOS 5D Mark II", lens, 24.0, 2000.0);
        QVERIFY(bad.unusableSetting && bad.choice.isEmpty() && !bad.correctsNothing);
    }

    void lensProfileIsALensCorrection() {
        // Cleared with the manual controls for work on the photo as shown, which has it already.
        Adjustments edits;
        edits.lensProfile = canonZoomAt(24);
        edits.values[Adjustments::LensDistortion] = 10;
        Adjustments cleared = edits;
        cleared.clearLens();
        QVERIFY(cleared.lensProfile.isEmpty());
        QVERIFY(!(edits == cleared));
        QImage shown(120, 80, QImage::Format_ARGB32);
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x)
                shown.setPixel(x, y, qRgb(30 + x, 40 + y, 90));
        QCOMPARE(mixerInput(shown, edits), mixerInput(shown, Adjustments()));
        const auto toned = autoTone(shown, edits), plain = autoTone(shown, Adjustments());
        QVERIFY(toned && plain);
        QCOMPARE(toned->values[Adjustments::Exposure], plain->values[Adjustments::Exposure]);
        QVERIFY(toned->lensProfile == edits.lensProfile);
        // In the Lens corrections group, which presets leave out. editfields copies it as is; the
        // editor's paste evaluates it for each photo's own lens (EditorTests).
        Adjustments target;
        const auto pasted = editfields::apply(target, QSize(60, 40), edits, QSize(60, 40), editfields::fieldsOf({"lens"}));
        QVERIFY(pasted.lensProfile == edits.lensProfile);
        const auto toned2 = editfields::apply(target, QSize(60, 40), edits, QSize(60, 40), editfields::fieldsOf({"tone"}));
        QVERIFY(toned2.lensProfile.isEmpty());
        // A RAW-preserving DNG can't hold it.
        QVERIFY(!dngKeepsGeometry(edits));
        Adjustments profileOnly;
        profileOnly.lensProfile = edits.lensProfile;
        QVERIFY(!dngKeepsGeometry(profileOnly));
        QTemporaryDir dir;
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng")));
        QCOMPARE(int(writeRawDngExport(dir.filePath("camera.dng"), dir.filePath("out.dng"), profileOnly, QSize(64, 48), false,
                                       std::nullopt, nullptr, nullptr)),
                 int(ExportResult::DngWarped));
        QVERIFY(!QFileInfo::exists(dir.filePath("out.dng")));
    }

    // Issue #18, slice 2: defringe. A dark/bright edge with a fringe band of the given color between
    // them, 3 px wide, beside a flat patch of the same color away from any edge.
    static QImage fringedEdge(QRgb fringe, int width = 120) {
        QImage image(width, 40, QImage::Format_ARGB32);
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < width; ++x)
                image.setPixel(x, y, x < 30 ? qRgb(20, 20, 20) : x < 33 ? fringe : x < 70 ? qRgb(235, 235, 235) : fringe);
        return image;
    }

    static double chroma(QRgb p) {
        return std::max({qRed(p), qGreen(p), qBlue(p)}) - std::min({qRed(p), qGreen(p), qBlue(p)});
    }

    void defringeRemovesPurpleAndGreenAtEdges() {
        // Fringes of the default purple (285 degrees) and green (100 degrees).
        const QRgb purple = QColor::fromHsv(285, 180, 170).rgb(), green = QColor::fromHsv(100, 180, 170).rgb();
        for (const auto &[color, amount] : {std::pair{purple, Adjustments::DefringePurple},
                                            std::pair{green, Adjustments::DefringeGreen}}) {
            const QImage image = fringedEdge(color);
            Adjustments edits;
            edits.values[amount] = 100;
            QVERIFY(defringe::hasDefringe(edits));
            const QImage out = defringe::apply(image, edits, 1.0);
            // The band loses at least 80% of its chroma and keeps its brightness.
            for (int x = 30; x < 33; ++x) {
                QVERIFY2(chroma(out.pixel(x, 20)) <= 0.2 * chroma(image.pixel(x, 20)),
                         qPrintable(QString("%1 at %2: %3").arg(int(amount)).arg(x).arg(chroma(out.pixel(x, 20)))));
                const auto luma = [](QRgb p) { return 0.2126 * qRed(p) + 0.7152 * qGreen(p) + 0.0722 * qBlue(p); };
                QVERIFY(std::abs(luma(out.pixel(x, 20)) - luma(image.pixel(x, 20))) <= 1);
            }
            // The flat patch, away from any edge, is untouched, and so are the edge's gray sides.
            for (int x = 80; x < 120; ++x)
                QCOMPARE(out.pixel(x, 20), image.pixel(x, 20));
            QCOMPARE(out.pixel(10, 20), image.pixel(10, 20));
            QCOMPARE(out.pixel(50, 20), image.pixel(50, 20));
            // The other range leaves it alone.
            Adjustments other;
            other.values[amount == Adjustments::DefringePurple ? Adjustments::DefringeGreen : Adjustments::DefringePurple] = 100;
            QCOMPARE(defringe::apply(image, other, 1.0), image);
        }
        // A red edge isn't a fringe of either range.
        const QImage red = fringedEdge(qRgb(200, 30, 30));
        Adjustments both;
        both.values[Adjustments::DefringePurple] = 100;
        both.values[Adjustments::DefringeGreen] = 100;
        QCOMPARE(defringe::apply(red, both, 1.0), red);
        // The hue controls alone do nothing.
        Adjustments hueOnly;
        hueOnly.values[Adjustments::DefringePurpleHue] = 50;
        QVERIFY(!defringe::hasDefringe(hueOnly));
        QCOMPARE(defringe::apply(red, hueOnly, 1.0), red);
    }

    void defringeHueMovesTheRange() {
        // A blue-violet fringe at 245 degrees is outside the default purple range (285 +- 45) and
        // inside it moved by -40 degrees.
        const QImage image = fringedEdge(QColor::fromHsv(235, 180, 170).rgb());
        Adjustments edits;
        edits.values[Adjustments::DefringePurple] = 100;
        QCOMPARE(defringe::apply(image, edits, 1.0), image);
        edits.values[Adjustments::DefringePurpleHue] = -100;
        const QImage moved = defringe::apply(image, edits, 1.0);
        QVERIFY(chroma(moved.pixel(31, 20)) < 0.2 * chroma(image.pixel(31, 20)));
        // Green moved toward yellow catches a yellow-green fringe at 65 degrees.
        const QImage yellowish = fringedEdge(QColor::fromHsv(55, 180, 170).rgb());
        Adjustments greenEdits;
        greenEdits.values[Adjustments::DefringeGreen] = 100;
        QCOMPARE(defringe::apply(yellowish, greenEdits, 1.0), yellowish);
        greenEdits.values[Adjustments::DefringeGreenHue] = -100;
        QVERIFY(chroma(defringe::apply(yellowish, greenEdits, 1.0).pixel(31, 20)) < 0.2 * chroma(yellowish.pixel(31, 20)));
    }

    void defringeAgreesAtEveryScaleAndDepth() {
        const QImage image = fringedEdge(QColor::fromHsv(285, 180, 170).rgb(), 240);
        Adjustments edits;
        edits.values[Adjustments::DefringePurple] = 70;
        // 16 bits match 8.
        const QImage shallow = applyEffects(image, edits, 1.0);
        const QImage deep = applyEffects(image.convertToFormat(QImage::Format_RGBA64), edits, 1.0)
                                .convertToFormat(QImage::Format_ARGB32);
        for (int x = 0; x < 240; ++x)
            for (const int c : {0, 1, 2}) {
                const auto at = [&](const QImage &i) {
                    const QRgb p = i.pixel(x, 20);
                    return c == 0 ? qRed(p) : c == 1 ? qGreen(p) : qBlue(p);
                };
                QVERIFY2(std::abs(at(deep) - at(shallow)) <= 1, qPrintable(QString::number(x)));
            }
        // A half-size preview defringes the band at its scale: the band is gone there too.
        const QImage half = image.scaled(120, 20, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage preview = applyEffects(half, edits, 0.5);
        QVERIFY(chroma(preview.pixel(15, 10)) < 0.5 * chroma(half.pixel(15, 10)));
        // Through developPhoto, so an export defringes.
        QVERIFY(developPhoto(image, edits) != developPhoto(image, Adjustments{}));
    }
    // Issue #21: with Glow style, Spread, and Warmth at 0, Glow renders exactly as it did before them:
    // byte for byte as Photo Lab 4782d5e's code, copied in oldGlow, at both depths.
    void glowStylesAtZeroRenderAsBefore() {
        const QImage scene = glowScene();
        for (const int amount : {1, 60, 100}) {
            Adjustments glow;
            glow.values[Adjustments::Glow] = amount;
            QCOMPARE(pixelHash(applyEffects(scene, glow)), pixelHash(oldGlow<Pixels8>(scene, amount)));
            const QImage deep = scene.convertToFormat(QImage::Format_RGBA64);
            QCOMPARE(pixelHash(applyEffects(deep, glow)), pixelHash(oldGlow<Pixels16>(deep, amount)));
            const QImage opaque = scene.convertToFormat(QImage::Format_RGBX64);
            QCOMPARE(pixelHash(applyEffects(opaque, glow)), pixelHash(oldGlow<Pixels16>(opaque, amount)));
        }
        // Without Glow, the style, spread, and warmth do nothing: the image comes back as it was.
        const QImage opaque = scene.convertToFormat(QImage::Format_RGB32);
        for (const auto &[style, spread, warmth] : {std::tuple{3, 0, 0}, {1, 100, -100}, {2, -40, 70}}) {
            Adjustments edits;
            edits.values[Adjustments::GlowStyle] = style;
            edits.values[Adjustments::GlowSpread] = spread;
            edits.values[Adjustments::GlowWarmth] = warmth;
            QCOMPARE(pixelHash(applyEffects(opaque, edits)), pixelHash(opaque));
            QCOMPARE(pixelHash(developPhoto(scene, edits)), pixelHash(developPhoto(scene, Adjustments{})));
        }
    }

    // Issue #21 slice 2: with grain size and roughness and vignette midpoint, roundness, and feather at
    // 0, Vignette and Grain render byte for byte as Photo Lab 4db050f's code, copied in
    // oldVignetteGrain, at both depths, on frames wider, taller, larger, and smaller than the grain's grid.
    void grainAndVignetteRefinementsAtZeroRenderAsBefore() {
        for (const QSize size : {QSize(240, 160), QSize(97, 203), QSize(2600, 1400)}) {
            const QImage scene = glowScene(size.width(), size.height());
            for (const auto &[vignette, grain] : {std::pair{-60, 0}, {0, 35}, {45, 100}, {-100, 1}}) {
                Adjustments edits;
                edits.values[Adjustments::Vignette] = vignette;
                edits.values[Adjustments::Grain] = grain;
                const QString name = QString("%1×%2 vignette %3 grain %4").arg(size.width()).arg(size.height())
                                         .arg(vignette).arg(grain);
                QVERIFY2(pixelHash(applyEffects(scene, edits)) == pixelHash(oldVignetteGrain<Pixels8>(scene, vignette, grain)),
                         qPrintable(name));
                const QImage deep = scene.convertToFormat(QImage::Format_RGBA64);
                QVERIFY2(pixelHash(applyEffects(deep, edits)) == pixelHash(oldVignetteGrain<Pixels16>(deep, vignette, grain)),
                         qPrintable(name));
                const QImage opaque = scene.convertToFormat(QImage::Format_RGBX64);
                QVERIFY2(pixelHash(applyEffects(opaque, edits)) ==
                             pixelHash(oldVignetteGrain<Pixels16>(opaque, vignette, grain)),
                         qPrintable(name));
            }
        }
    }

    // Issue #21: each style's halo around a bright patch on dark has its own profile.
    void glowStylesHaveDistinctProfiles() {
        const QImage scene = glowScene(600, 400);
        // The patch is 48 pixels square, x and y from 272 and 176; d counts pixels right of its right edge.
        const auto render = [&](int style, int spread = 0, int warmth = 0, int amount = 60) {
            Adjustments edits;
            edits.values[Adjustments::Glow] = amount;
            edits.values[Adjustments::GlowStyle] = style;
            edits.values[Adjustments::GlowSpread] = spread;
            edits.values[Adjustments::GlowWarmth] = warmth;
            return applyEffects(scene, edits);
        };
        const auto lift = [&](const QImage &out, int d, int channel = -1) {
            const QRgb before = scene.pixel(320 + d, 200), after = out.pixel(320 + d, 200);
            return channel == 0 ? qRed(after) - qRed(before)
                 : channel == 2 ? qBlue(after) - qBlue(before)
                                : qGray(after) - qGray(before);
        };
        // How far the halo reaches: the last distance it lifts the ground by 2 or more.
        const auto reach = [&](const QImage &out) {
            int last = -1;
            for (int d = 0; d < 270; ++d)
                if (lift(out, d) >= 2)
                    last = d;
            return last;
        };
        const QImage glow = render(Adjustments::GlowStyleGlow), bloom = render(Adjustments::GlowStyleBloom),
                     halation = render(Adjustments::GlowStyleHalation),
                     diffusion = render(Adjustments::GlowStyleDiffusion);
        // Glow: a neutral halo some 15 pixels wide.
        QVERIFY(lift(glow, 2) > 30);
        QVERIFY(std::abs(lift(glow, 2, 0) - lift(glow, 2, 2)) <= 2);
        QVERIFY(reach(glow) > 8 && reach(glow) < 30);
        // Bloom reaches much further, with a softer start.
        QVERIFY2(reach(bloom) > 2 * reach(glow), qPrintable(QString("%1 %2").arg(reach(bloom)).arg(reach(glow))));
        QVERIFY(lift(bloom, 40) > lift(glow, 40));
        QVERIFY(lift(bloom, 2) < lift(glow, 2));
        // Halation is a narrower red-orange fringe.
        QVERIFY(reach(halation) > 0 && reach(halation) < reach(glow));
        QVERIFY(lift(halation, 2, 0) > 30);
        QVERIFY(lift(halation, 2, 0) > 4 * lift(halation, 2, 2));
        // Diffusion softens: the patch's edge darkens as the ground beside it lifts, the ground far
        // away lifts too, and the photo loses contrast, where Glow adds it.
        QVERIFY(lift(diffusion, -5) < -4);
        QVERIFY(lift(diffusion, 2) > 10);
        QVERIFY(qGray(diffusion.pixel(10, 10)) >= qGray(scene.pixel(10, 10)) + 2);
        QCOMPARE(glow.pixel(10, 10), scene.pixel(10, 10));
        const auto deviation = [](const QImage &image) {
            double sum = 0, squares = 0;
            const int count = image.width() * image.height();
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const int g = qGray(image.pixel(x, y));
                    sum += g;
                    squares += double(g) * g;
                }
            return std::sqrt(squares / count - (sum / count) * (sum / count));
        };
        QVERIFY(deviation(diffusion) < 0.98 * deviation(scene));
        QVERIFY(deviation(glow) > deviation(scene));
        // Along the ramp, the dark end lifts more than the light end.
        QVERIFY(qGray(diffusion.pixel(5, 395)) - qGray(scene.pixel(5, 395)) >
                qGray(diffusion.pixel(594, 395)) - qGray(scene.pixel(594, 395)) + 3);

        // Spread widens the falloff (and Diffusion's softening of the patch) and narrows it below 0.
        for (const int style : {Adjustments::GlowStyleGlow, Adjustments::GlowStyleBloom, Adjustments::GlowStyleHalation}) {
            const int narrow = reach(render(style, -60)), usual = reach(render(style)), wide = reach(render(style, 60));
            QVERIFY2(narrow < usual && usual < wide,
                     qPrintable(QString("style %1: %2 %3 %4").arg(style).arg(narrow).arg(usual).arg(wide)));
        }
        QVERIFY(lift(render(Adjustments::GlowStyleDiffusion, 60), -20) < lift(diffusion, -20));
        QVERIFY(lift(render(Adjustments::GlowStyleDiffusion, -60), 6) < lift(diffusion, 6));

        // Warmth tints the halo: warm is redder than blue, cool bluer than red.
        for (const int style : {Adjustments::GlowStyleGlow, Adjustments::GlowStyleBloom, Adjustments::GlowStyleDiffusion}) {
            const QImage warm = render(style, 0, 100), cool = render(style, 0, -100);
            QVERIFY2(lift(warm, 3, 0) > lift(warm, 3, 2) + 3, qPrintable(QString::number(style)));
            QVERIFY2(lift(cool, 3, 2) > lift(cool, 3, 0) + 3, qPrintable(QString::number(style)));
        }
        QVERIFY(lift(render(Adjustments::GlowStyleHalation, 0, -100), 2, 2) > lift(halation, 2, 2));
        // A radius's floor holds after the spread: on a photo 100 pixels wide Glow's 5-pixel floor
        // already applies at spread -60, so -100 is no narrower.
        {
            const QImage tiny = glowScene(100, 64);
            const auto tinyGlow = [&](int style, int spread) {
                Adjustments edits;
                edits.values[Adjustments::Glow] = 60;
                edits.values[Adjustments::GlowStyle] = style;
                edits.values[Adjustments::GlowSpread] = spread;
                return applyEffects(tiny, edits);
            };
            for (int style = 0; style < Adjustments::GlowStyles; ++style)
                QVERIFY2(tinyGlow(style, -100) == tinyGlow(style, -60), qPrintable(QString::number(style)));
        }
        // Every style grows with Glow.
        for (int style = 0; style < Adjustments::GlowStyles; ++style)
            QVERIFY(std::abs(lift(render(style, 0, 0, 100), 3)) > std::abs(lift(render(style, 0, 0, 30), 3)));
    }

    // Halation lands mostly on the dark side of an edge; Glow's screen alone favors it far less.
    void halationFavorsTheDarkSide() {
        // Dark ground, a white bar, then a light gray below Halation's threshold.
        QImage scene(240, 60, QImage::Format_ARGB32);
        for (int y = 0; y < scene.height(); ++y)
            for (int x = 0; x < scene.width(); ++x) {
                const int tone = x < 100 ? 30 : x < 140 ? 255 : 170;
                scene.setPixel(x, y, qRgb(tone, tone, tone));
            }
        const auto ratio = [&](int style) {
            Adjustments edits;
            edits.values[Adjustments::Glow] = 80;
            edits.values[Adjustments::GlowStyle] = style;
            const QImage out = applyEffects(scene, edits);
            const int dark = qRed(out.pixel(97, 30)) - 30, light = qRed(out.pixel(142, 30)) - 170;
            return std::pair{dark, std::max(light, 1)};
        };
        const auto [halationDark, halationLight] = ratio(Adjustments::GlowStyleHalation);
        const auto [glowDark, glowLight] = ratio(Adjustments::GlowStyleGlow);
        QVERIFY(halationDark > 15);
        QVERIFY2(double(halationDark) / halationLight > 2.0 * glowDark / glowLight,
                 qPrintable(QString("%1/%2 %3/%4").arg(halationDark).arg(halationLight).arg(glowDark).arg(glowLight)));
    }

    // Each style's radii follow the frame's size, so a preview of a smaller copy looks like the export
    // made smaller; and 16 bits look like 8.
    void glowStylesAgreeAtEveryScaleAndDepth() {
        const QImage full = glowScene(1200, 800);
        const QImage small = full.scaled(300, 200, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (int style = 0; style < Adjustments::GlowStyles; ++style)
            for (const int spread : {-50, 0, 50}) {
                Adjustments edits;
                edits.values[Adjustments::Glow] = 70;
                edits.values[Adjustments::GlowStyle] = style;
                edits.values[Adjustments::GlowSpread] = spread;
                edits.values[Adjustments::GlowWarmth] = 40;
                const QString name = QString("style %1 spread %2").arg(style).arg(spread);
                const QImage exported = applyEffects(full, edits, 1.0)
                                            .scaled(300, 200, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                const QImage preview = applyEffects(small, edits, 0.25);
                // Pixel by pixel they differ by under a tenth of what the effect changes, and the
                // light each adds is the same within 5%.
                double difference = 0, change = 0, added = 0, addedInPreview = 0;
                for (int y = 0; y < 200; ++y)
                    for (int x = 0; x < 300; ++x) {
                        const int before = qGray(small.pixel(x, y)), after = qGray(exported.pixel(x, y));
                        difference += std::abs(after - qGray(preview.pixel(x, y)));
                        change += std::abs(after - before);
                        added += after - before;
                        addedInPreview += qGray(preview.pixel(x, y)) - before;
                    }
                QVERIFY2(change > 1000 && difference < 0.1 * change,
                         qPrintable(name + QString(": %1 of %2").arg(difference).arg(change)));
                QVERIFY2(std::abs(added - addedInPreview) < 0.05 * std::abs(added),
                         qPrintable(name + QString(": %1 and %2").arg(added).arg(addedInPreview)));
                // The 8-bit light maps round to whole levels; Glow itself differs by up to 4.
                const QImage deep = applyEffects(small.convertToFormat(QImage::Format_RGBA64), edits, 0.25)
                                        .convertToFormat(QImage::Format_ARGB32);
                QVERIFY2(largestChannelDifference(deep, preview) <= 6,
                         qPrintable(name + QString(": %1").arg(largestChannelDifference(deep, preview))));
            }
    }

    // Issue #21 slice 2: Grain's size and roughness and Vignette's midpoint, roundness, and feather do
    // nothing without Grain or Vignette.
    void grainAndVignetteRefinementsNeedTheirControl() {
        const QImage scene = glowScene().convertToFormat(QImage::Format_RGB32);
        for (const auto &[size, roughness, midpoint, roundness, feather] :
             {std::tuple{100, 0, 0, 0, 0}, {0, -100, 0, 0, 0}, {-50, 70, -100, 100, -100}, {0, 0, 40, -60, 80}}) {
            Adjustments edits;
            edits.values[Adjustments::GrainSize] = size;
            edits.values[Adjustments::GrainRoughness] = roughness;
            edits.values[Adjustments::VignetteMidpoint] = midpoint;
            edits.values[Adjustments::VignetteRoundness] = roundness;
            edits.values[Adjustments::VignetteFeather] = feather;
            QCOMPARE(pixelHash(applyEffects(scene, edits)), pixelHash(scene));
            // Each refines only its own control: the vignette's leave Grain alone, and the grain's Vignette.
            Adjustments grain = edits;
            grain.values[Adjustments::Grain] = 50;
            Adjustments plainGrain;
            plainGrain.values[Adjustments::Grain] = 50;
            plainGrain.values[Adjustments::GrainSize] = size;
            plainGrain.values[Adjustments::GrainRoughness] = roughness;
            QCOMPARE(pixelHash(applyEffects(scene, grain)), pixelHash(applyEffects(scene, plainGrain)));
            Adjustments vignette = edits;
            vignette.values[Adjustments::Vignette] = -50;
            Adjustments plainVignette = vignette;
            plainVignette.values[Adjustments::GrainSize] = plainVignette.values[Adjustments::GrainRoughness] = 0;
            QCOMPARE(pixelHash(applyEffects(scene, vignette)), pixelHash(applyEffects(scene, plainVignette)));
        }
    }

    // Issue #21 slice 2: grain is the same every time it renders, whatever its size and roughness, through
    // the effects and through a cropped develop, as refreshes and repeated exports need.
    void grainRendersTheSameEachTime() {
        const QImage scene = glowScene(900, 600);
        for (const auto &[size, roughness] : {std::pair{0, 0}, {-100, -100}, {100, 100}, {37, -63}, {-71, 29}}) {
            Adjustments edits;
            edits.values[Adjustments::Grain] = 60;
            edits.values[Adjustments::GrainSize] = size;
            edits.values[Adjustments::GrainRoughness] = roughness;
            const QByteArray first = pixelHash(applyEffects(scene, edits));
            QVERIFY(first != pixelHash(scene));
            for (int i = 0; i < 3; ++i)
                QCOMPARE(pixelHash(applyEffects(scene.copy(), edits)), first);
            edits.crop = QRect(100, 50, 640, 420);
            const QByteArray cropped = pixelHash(developPhoto(scene, edits));
            QCOMPARE(pixelHash(developPhoto(scene, edits)), cropped);
            const QImage deep = scene.convertToFormat(QImage::Format_RGBX64);
            QCOMPARE(pixelHash(developPhoto(deep, edits, true)), pixelHash(developPhoto(deep, edits, true)));
        }
    }

    // Issue #21 slice 2: Size scales the grain's cells, measured by how alike neighboring pixels are,
    // keeping its strength; Roughness changes its character the same way: a finer layer makes neighbors
    // less alike, smoothing more alike, also keeping about the same strength.
    void grainSizeAndRoughnessChangeItsCharacter() {
        // 2,500 pixels across: a cell is two pixels at size 0.
        const QSize frame(2500, 1000);
        const GrainField fine = grainField(frame, -50, 0), usual = grainField(frame, 0, 0), coarse = grainField(frame, 50, 0),
                         coarsest = grainField(frame, 100, 0);
        const auto report = [](const GrainField &a, const GrainField &b) {
            return qPrintable(QString("%1 %2 / %3 %4").arg(a.neighborCorrelation()).arg(a.deviation())
                                  .arg(b.neighborCorrelation()).arg(b.deviation()));
        };
        // One-pixel cells are independent; two-pixel cells about half alike, four about three quarters.
        QVERIFY2(std::abs(fine.neighborCorrelation()) < 0.05, report(fine, usual));
        QVERIFY2(std::abs(usual.neighborCorrelation() - 0.5) < 0.05, report(usual, fine));
        QVERIFY2(std::abs(coarse.neighborCorrelation() - 0.75) < 0.05, report(coarse, usual));
        QVERIFY2(coarsest.neighborCorrelation() > coarse.neighborCorrelation() + 0.08, report(coarsest, coarse));
        // How far the grain reaches: alike at 4 pixels only when coarse.
        QVERIFY(std::abs(usual.neighborCorrelation(4)) < 0.05 && coarsest.neighborCorrelation(4) > 0.4);
        for (const GrainField *field : {&fine, &coarse, &coarsest})
            QVERIFY2(std::abs(field->deviation() / usual.deviation() - 1) < 0.05, report(*field, usual));

        const GrainField rough = grainField(frame, 100, 100), smooth = grainField(frame, 100, -100),
                         halfSmooth = grainField(frame, 100, -50);
        QVERIFY2(rough.neighborCorrelation() < coarsest.neighborCorrelation() - 0.08, report(rough, coarsest));
        QVERIFY2(smooth.neighborCorrelation() > coarsest.neighborCorrelation() + 0.08, report(smooth, coarsest));
        QVERIFY2(halfSmooth.neighborCorrelation() > coarsest.neighborCorrelation() &&
                     halfSmooth.neighborCorrelation() < smooth.neighborCorrelation(), report(halfSmooth, smooth));
        // Smoothing leaves no steps at the cells' edges: neighbors differ far less often by a lot.
        const auto jumps = [](const GrainField &field) {
            int count = 0;
            for (int y = 0; y < field.height; ++y)
                for (int x = 0; x + 1 < field.width; ++x)
                    count += std::abs(field.at(x + 1, y) - field.at(x, y)) > 4;
            return count;
        };
        QVERIFY2(jumps(smooth) < jumps(coarsest) / 4, qPrintable(QString("%1 %2").arg(jumps(smooth)).arg(jumps(coarsest))));
        QVERIFY2(std::abs(rough.deviation() / coarsest.deviation() - 1) < 0.05, report(rough, coarsest));
        QVERIFY2(std::abs(smooth.deviation() / coarsest.deviation() - 1) < 0.15, report(smooth, coarsest));
    }

    // Issue #21 slice 2: the grain's cells are a fixed share of the frame, so a preview half the export's
    // size samples exactly the export's pattern at every other pixel, whatever the size and roughness;
    // at a size between, the grain is as strong in a preview as in the export.
    void grainPreviewSamplesTheExportsPattern() {
        for (const auto &[size, roughness] : {std::pair{0, 0}, {-60, 0}, {80, 0}, {40, 100}, {100, -100}, {-30, -40}}) {
            const QString name = QString("size %1 roughness %2").arg(size).arg(roughness);
            const GrainField exported = grainField(QSize(2400, 1600), size, roughness);
            const GrainField preview = grainField(QSize(1200, 800), size, roughness);
            for (int y = 0; y < 800; y += 7)
                for (int x = 0; x < 1200; ++x)
                    QVERIFY2(preview.at(x, y) == exported.at(2 * x, 2 * y),
                             qPrintable(name + QString(" at %1,%2").arg(x).arg(y)));
            const GrainField odd = grainField(QSize(1000, 667), size, roughness);
            QVERIFY2(std::abs(odd.deviation() / exported.deviation() - 1) < 0.1,
                     qPrintable(name + QString(": %1 %2").arg(odd.deviation()).arg(exported.deviation())));
        }
    }

    // Issue #21 slice 2: the vignette follows the cropped frame, its refinements too: a crop's vignette is
    // the vignette of a frame that size, centered on the crop, and a crop of the frame's shape at half its
    // size has the frame's profile at half the scale.
    void vignetteFollowsTheCrop() {
        QImage photo(600, 400, QImage::Format_RGB32);
        photo.fill(qRgb(160, 160, 160));
        for (const auto &[midpoint, roundness, feather] :
             {std::tuple{0, 0, 0}, {-60, 0, 0}, {50, 100, -40}, {0, -100, 70}, {30, -40, -100}}) {
            const QString name = QString("midpoint %1 roundness %2 feather %3").arg(midpoint).arg(roundness).arg(feather);
            Adjustments edits;
            edits.values[Adjustments::Vignette] = -100;
            edits.values[Adjustments::VignetteMidpoint] = midpoint;
            edits.values[Adjustments::VignetteRoundness] = roundness;
            edits.values[Adjustments::VignetteFeather] = feather;
            edits.crop = QRect(90, 40, 360, 300);
            const QImage cropped = developPhoto(photo, edits);
            QCOMPARE(cropped.size(), QSize(360, 300));
            const QImage alone = vignetted(QSize(360, 300), midpoint, roundness, feather);
            QVERIFY2(largestChannelDifference(cropped, alone) == 0, qPrintable(name));
            // Lightest at the crop's center, darkest at its corners, the same at each.
            const auto dark = vignetteDarkening(cropped);
            QVERIFY2(dark(180, 150) < 0.05 && dark(0, 0) > 0.5, qPrintable(name));
            for (const auto &[x, y] : {std::pair{359, 0}, {0, 299}, {359, 299}})
                QVERIFY2(std::abs(dark(x, y) - dark(0, 0)) < 0.01, qPrintable(name));
            QVERIFY2(std::abs(dark(0, 150) - dark(359, 150)) < 0.01 && std::abs(dark(180, 0) - dark(180, 299)) < 0.01,
                     qPrintable(name));

            edits.crop = QRect(150, 100, 300, 200);
            const auto half = vignetteDarkening(developPhoto(photo, edits));
            edits.crop = {};
            const auto whole = vignetteDarkening(developPhoto(photo, edits));
            double worst = 0;
            for (int y = 0; y < 200; y += 3)
                for (int x = 0; x < 300; x += 3)
                    worst = std::max(worst, std::abs(half(x, y) - whole(2 * x, 2 * y)));
            QVERIFY2(worst < 0.04, qPrintable(name + QString(": %1").arg(worst)));
        }
    }

    // Issue #21 slice 2: Midpoint moves where the darkening starts, Feather widens or narrows it, and
    // Roundness takes the frame's ellipse toward a circle or the frame's own rectangle.
    void vignetteRefinementsShapeItsProfile() {
        const QSize frame(600, 400);
        const auto usual = vignetteDarkening(vignetted(frame));
        // Along the diagonal from the center (0) to the top-left corner (1).
        const auto diagonal = [](const std::function<double(int, int)> &dark, double t) {
            return dark(int(std::lround(299.5 - t * 299.5)), int(std::lround(199.5 - t * 199.5)));
        };
        // Where it first darkens by 5% along the diagonal.
        const auto start = [&](const std::function<double(int, int)> &dark) {
            for (int i = 0; i <= 200; ++i)
                if (diagonal(dark, i / 200.0) >= 0.05)
                    return i / 200.0;
            return 2.0;
        };
        // How long it takes, along the diagonal, to go from 10% to 60% darker.
        const auto rise = [&](const std::function<double(int, int)> &dark) {
            double from = -1, to = -1;
            for (int i = 0; i <= 400; ++i) {
                const double t = i / 400.0, d = diagonal(dark, t);
                if (from < 0 && d >= 0.1)
                    from = t;
                if (to < 0 && d >= 0.6)
                    to = t;
            }
            return to < 0 ? 2.0 : to - from;
        };
        QVERIFY(usual(300, 200) == 0 && usual(0, 0) > 0.7);

        const auto later = vignetteDarkening(vignetted(frame, 100)), earlier = vignetteDarkening(vignetted(frame, -100));
        QVERIFY2(start(later) > start(usual) + 0.1 && start(earlier) < start(usual) - 0.1,
                 qPrintable(QString("%1 %2 %3").arg(start(earlier)).arg(start(usual)).arg(start(later))));
        QVERIFY(diagonal(later, 0.7) < diagonal(usual, 0.7) && diagonal(earlier, 0.7) > diagonal(usual, 0.7));
        QVERIFY(later(300, 200) == 0 && later(0, 0) > 0.6);

        const auto soft = vignetteDarkening(vignetted(frame, 0, 0, 100)), hard = vignetteDarkening(vignetted(frame, 0, 0, -100));
        QVERIFY2(rise(soft) > 1.4 * rise(usual) && rise(hard) < 0.6 * rise(usual),
                 qPrintable(QString("%1 %2 %3").arg(rise(hard)).arg(rise(usual)).arg(rise(soft))));
        QVERIFY(hard(0, 0) > 0.7 && hard(300, 200) == 0);

        // The frame is wider than tall. Its ellipse darkens the middles of the four edges alike; a circle
        // darkens the left and right ones more, nearer the corners' darkness; a rectangle all four as
        // much as the corners. The corners keep their darkness.
        const auto round = vignetteDarkening(vignetted(frame, 0, 100)), square = vignetteDarkening(vignetted(frame, 0, -100));
        QVERIFY(std::abs(usual(0, 200) - usual(300, 0)) < 0.02);
        QVERIFY2(round(0, 200) > round(300, 0) + 0.1,
                 qPrintable(QString("%1 %2").arg(round(0, 200)).arg(round(300, 0))));
        QVERIFY(round(300, 0) < usual(300, 0) && round(0, 200) > usual(0, 200));
        QVERIFY2(square(0, 200) > usual(0, 200) + 0.2 && square(300, 0) > usual(300, 0) + 0.2 &&
                     std::abs(square(0, 200) - square(0, 0)) < 0.03,
                 qPrintable(QString("%1 %2 %3").arg(square(0, 200)).arg(square(300, 0)).arg(square(0, 0))));
        for (const auto *shape : {&round, &square})
            QVERIFY(std::abs((*shape)(0, 0) - usual(0, 0)) < 0.02 && (*shape)(300, 200) == 0);
        // A lightening vignette follows the same shapes.
        const auto light = [&](int roundness) {
            const QImage out = vignetted(frame, 0, roundness, 0, 100);
            return qGreen(out.pixel(0, 200)) - qGreen(out.pixel(300, 0));
        };
        QVERIFY(light(100) > 10 && std::abs(light(0)) <= 1);
    }


    // Masks (issue #22). The marked fixture: a mid-gray ramp with a white square landmark at the
    // photo's upper left quarter, so a mask placed over it in the unturned photo can be followed.
    static QImage maskFixture(QSize size) {
        QImage image(size, QImage::Format_ARGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int tone = 70 + 60 * x / size.width() + 30 * y / size.height();
                image.setPixel(x, y, qRgb(tone, tone, tone + 6));
            }
        const int side = size.width() / 10;
        for (int y = size.height() / 4 - side / 2; y < size.height() / 4 + side / 2; ++y)
            for (int x = size.width() / 4 - side / 2; x < size.width() / 4 + side / 2; ++x)
                image.setPixel(x, y, qRgb(240, 240, 240));
        return image;
    }

    static Adjustments::Mask radialMask(QPointF center, double radius, int exposure, int feather = 50) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Radial 1";
        mask.kind = Adjustments::Mask::Radial;
        mask.center = center;
        mask.radiusX = mask.radiusY = radius;
        mask.feather = feather;
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    static Adjustments::Mask linearMask(QPointF start, QPointF end, int exposure) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Linear 1";
        mask.start = start;
        mask.end = end;
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    static int maxDifference(const QImage &a, const QImage &b, const std::function<bool(int, int)> &where) {
        const QImage x = a.convertToFormat(QImage::Format_ARGB32), y = b.convertToFormat(QImage::Format_ARGB32);
        int worst = 0;
        for (int row = 0; row < x.height(); ++row)
            for (int col = 0; col < x.width(); ++col)
                if (where(col, row)) {
                    const QRgb p = x.pixel(col, row), q = y.pixel(col, row);
                    worst = std::max({worst, std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)),
                                      std::abs(qBlue(p) - qBlue(q))});
                }
        return worst;
    }

    void masksLeaveOutsidePixelsAlone() {
        // Acceptance (issue #22): a mask over one part changes it, and pixels outside stay as they were,
        // in the export and in a preview.
        const QSize full(600, 400);
        const QImage photo = maskFixture(full);
        Adjustments plain;
        plain.values[Adjustments::Contrast] = 20;
        plain.values[Adjustments::Grain] = 0;
        Adjustments masked = plain;
        masked.masks = {radialMask({0.25, 0.25}, 0.25, 60)};
        masked.masks[0].local[Adjustments::Mask::LocalSaturation] = 40;
        masked.masks[0].local[Adjustments::Mask::LocalTemperature] = 30;
        const QImage without = developPhoto(photo, plain), with = developPhoto(photo, masked);
        const QRect reach = masks::reach(masked.masks[0], full);
        QVERIFY(!reach.isEmpty() && reach.width() < full.width() / 2);
        // Outside the mask's weight: exactly the photo without it.
        QCOMPARE(maxDifference(without, with, [&](int x, int y) {
                     return masks::weightAt(masked.masks[0], full, QPointF(x + 0.5, y + 0.5)) <= 0;
                 }),
                 0);
        // Inside, at full weight, the local exposure brightens it.
        // Beside the landmark, which is white already, within the fade's inner half.
        const QPoint middle(int(0.25 * full.width()), int(0.25 * full.height()) + 40);
        QVERIFY(qGreen(with.pixel(middle)) > qGreen(without.pixel(middle)) + 20);
        // A quarter-size preview agrees with the export scaled down, away from the mask's edge, and
        // outside it is the preview without the mask.
        const QSize small(150, 100);
        const QImage preview = developPhoto(photo.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), masked);
        const QImage previewWithout =
            developPhoto(photo.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), plain);
        QCOMPARE(maxDifference(preview, previewWithout, [&](int x, int y) {
                     return masks::weightAt(masked.masks[0], small, QPointF(x + 0.5, y + 0.5)) <= 0;
                 }),
                 0);
        const QImage scaledExport = with.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage scaledWithout = without.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const auto changeAt = [](const QImage &a, const QImage &b, QPoint p) { return qGreen(a.pixel(p)) - qGreen(b.pixel(p)); };
        const QPoint smallMiddle(middle.x() / 4, middle.y() / 4);
        QVERIFY2(std::abs(changeAt(preview, previewWithout, smallMiddle) - changeAt(scaledExport, scaledWithout, smallMiddle)) <= 3,
                 qPrintable(QString("%1 %2").arg(changeAt(preview, previewWithout, smallMiddle))
                                .arg(changeAt(scaledExport, scaledWithout, smallMiddle))));
        // At 16 bits the masked area develops as at 8.
        const QImage deep = developPhoto(photo, masked, true).convertToFormat(QImage::Format_ARGB32);
        QVERIFY(maxDifference(deep, with, [](int, int) { return true; }) <= 2);
        // A mask without local adjustments, or one whose weight misses the photo, changes nothing.
        Adjustments idle = plain;
        idle.masks = {radialMask({0.25, 0.25}, 0.25, 0)};
        QCOMPARE(developPhoto(photo, idle), without);
        Adjustments away = plain;
        away.masks = {radialMask({1.9, 1.9}, 0.05, 80)};
        QVERIFY(masks::reach(away.masks[0], full).isEmpty());
        QCOMPARE(developPhoto(photo, away), without);
    }

    void maskFeatherFadesSteadily() {
        // A linear mask on a flat field: full effect before start, none past end, and the change never
        // grows from start to end; a radial feather likewise from its center out.
        const QSize size(400, 100);
        QImage flat(size, QImage::Format_ARGB32);
        flat.fill(qRgb(110, 110, 110));
        Adjustments edits;
        edits.masks = {linearMask({0.2, 0.5}, {0.8, 0.5}, 50)};
        const QImage out = developPhoto(flat, edits), plain = developPhoto(flat, {});
        const int y = 50;
        int previous = 256;
        for (int x = 0; x < size.width(); ++x) {
            const int change = qGreen(out.pixel(x, y)) - qGreen(plain.pixel(x, y));
            QVERIFY2(change <= previous, qPrintable(QString("x %1: %2 after %3").arg(x).arg(change).arg(previous)));
            previous = change;
            if (x < 0.2 * size.width() - 1)
                QVERIFY(change > 20);
            if (x > 0.8 * size.width() + 1)
                QCOMPARE(change, 0);
        }
        // The weights themselves.
        const auto &mask = edits.masks[0];
        QCOMPARE(masks::weightAt(mask, size, {10, 50}), 1.0);
        QCOMPARE(masks::weightAt(mask, size, {200, 50}), 0.5);
        QCOMPARE(masks::weightAt(mask, size, {390, 50}), 0.0);
        const auto radial = radialMask({0.5, 0.5}, 0.4, 50, 60);
        double last = 1.0;
        for (int x = 200; x < 400; ++x) {
            const double w = masks::weightAt(radial, size, {x + 0.5, 50.5});
            QVERIFY(w <= last);
            last = w;
        }
        QCOMPARE(masks::weightAt(radial, size, {200.5, 50.5}), 1.0);
        // A hard edge at feather 0.
        const auto hard = radialMask({0.5, 0.5}, 0.4, 50, 0);
        const double edge = 0.4 * 0.5 * std::hypot(400.0, 100.0);
        QCOMPARE(masks::weightAt(hard, size, {200 + edge - 0.5, 50}), 1.0);
        QCOMPARE(masks::weightAt(hard, size, {200 + edge + 0.5, 50}), 0.0);
    }

    void invertedMaskSwapsInsideAndOutside() {
        const QSize size(300, 200);
        const QImage photo = maskFixture(size);
        Adjustments edits;
        edits.masks = {radialMask({0.5, 0.5}, 0.2, 60, 30)};
        auto inverted = edits;
        inverted.masks[0].invert = true;
        for (const QPointF p : {QPointF(150, 100), QPointF(10, 10), QPointF(200, 120), QPointF(150, 150)})
            QCOMPARE(masks::weightAt(inverted.masks[0], size, p), 1 - masks::weightAt(edits.masks[0], size, p));
        const QImage plain = developPhoto(photo, {}), in = developPhoto(photo, edits), out = developPhoto(photo, inverted);
        QCOMPARE(in.pixel(150, 100) == plain.pixel(150, 100), false);
        QCOMPARE(out.pixel(150, 100), plain.pixel(150, 100));
        QCOMPARE(in.pixel(5, 5), plain.pixel(5, 5));
        QVERIFY(qGreen(out.pixel(5, 5)) > qGreen(plain.pixel(5, 5)) + 20);
        // Inverted, a linear mask reaches the other side.
        const auto linear = linearMask({0.2, 0.5}, {0.8, 0.5}, 50);
        auto other = linear;
        other.invert = true;
        QVERIFY(masks::reach(linear, size).right() < 250 && masks::reach(other, size).left() > 50);
    }

    void severalMasksAddUpInOrder() {
        const QSize size(300, 200);
        QImage flat(size, QImage::Format_ARGB32);
        flat.fill(qRgb(100, 100, 100));
        Adjustments edits;
        auto left = linearMask({0.3, 0.5}, {0.4, 0.5}, 30);
        auto right = linearMask({0.7, 0.5}, {0.6, 0.5}, -30);
        right.id = "2";
        edits.masks = {left, right};
        const QImage out = developPhoto(flat, edits), plain = developPhoto(flat, {});
        Adjustments brighter;
        brighter.values[Adjustments::Exposure] = 90;
        Adjustments darker;
        darker.values[Adjustments::Exposure] = -90;
        QCOMPARE(out.pixel(10, 100), developPhoto(flat, brighter).pixel(10, 100));
        QCOMPARE(out.pixel(290, 100), developPhoto(flat, darker).pixel(290, 100));
        QCOMPARE(out.pixel(150, 100), plain.pixel(150, 100));
        // Overlapping, the changes add up.
        auto both = right;
        both.start = {0.3, 0.5};
        both.end = {0.4, 0.5};
        both.local[Adjustments::Mask::LocalExposure] = 30;
        edits.masks = {left, both};
        QVERIFY(qGreen(developPhoto(flat, edits).pixel(10, 100)) > qGreen(developPhoto(flat, brighter).pixel(10, 100)) + 5);
    }

    void maskLocalControlsAddToThePhotos() {
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 250;
        edits.values[Adjustments::Contrast] = -20;
        edits.values[Adjustments::Tint] = 90;
        Adjustments::Mask mask;
        mask.local[Adjustments::Mask::LocalExposure] = 50;
        mask.local[Adjustments::Mask::LocalContrast] = 30;
        mask.local[Adjustments::Mask::LocalTint] = 40;
        mask.local[Adjustments::Mask::LocalShadows] = -10;
        const auto local = masks::localEdits(edits, mask);
        // Exposure is 3 EV at 100, clamped to the control's range like the others.
        QCOMPARE(local.values[Adjustments::Exposure], 300);
        QCOMPARE(local.values[Adjustments::Contrast], 10);
        QCOMPARE(local.values[Adjustments::Tint], 100);
        QCOMPARE(local.values[Adjustments::Shadows], -10);
        mask.local[Adjustments::Mask::LocalExposure] = -100;
        QCOMPARE(masks::localEdits(edits, mask).values[Adjustments::Exposure], -50);
        // The local controls are the photo's Develop controls, which rebuild the base.
        for (const auto control : Adjustments::Mask::localControls)
            QVERIFY(rebuildsBase(control));
    }

    void masksTurnFlipStraightenAndCropWithThePhoto() {
        // Acceptance (issue #22): rotate, flip, straighten, and crop a masked photo; the edited region
        // stays on the landmark it was put on, and the transform the overlay's handles use agrees.
        const QSize size(480, 320);
        const QImage photo = maskFixture(size);
        // The mask is put toward the middle, so no crop cuts into it; the white landmark at a quarter
        // of each side shows where the photo's own content goes.
        const QPointF landmark(0.4, 0.45);
        for (int rotation = 0; rotation < 4; ++rotation)
            for (const bool flip : {false, true})
                for (const int straighten : {0, 85})
                    for (const int perspective : {0, 30}) {
                        Adjustments plain;
                        plain.rotation = rotation;
                        plain.flipHorizontal = flip;
                        plain.straighten = straighten;
                        plain.perspectiveVertical = perspective;
                        const QSize canvas = rotatedSize(size, rotation);
                        plain.crop = constrainCrop(QRect(QPoint(canvas.width() / 20, canvas.height() / 20),
                                                         canvas * 0.9),
                                                   canvas, warpOf(plain));
                        Adjustments masked = plain;
                        masked.masks = {radialMask(landmark, 0.1, 100, 20)};
                        const QImage without = developPhoto(photo, plain), with = developPhoto(photo, masked);
                        QCOMPARE(with.size(), without.size());
                        // Where the change is, weighted by how much.
                        double sx = 0, sy = 0, total = 0;
                        for (int y = 0; y < with.height(); ++y)
                            for (int x = 0; x < with.width(); ++x) {
                                const int change = qGreen(with.pixel(x, y)) - qGreen(without.pixel(x, y));
                                if (change > 3) {
                                    sx += change * (x + 0.5);
                                    sy += change * (y + 0.5);
                                    total += change;
                                }
                            }
                        QVERIFY(total > 0);
                        // The content: the landmark is where the same transform puts it (unless a
                        // straightened crop cuts into it).
                        double lx = 0, ly = 0, count = 0;
                        for (int y = 0; y < without.height(); ++y)
                            for (int x = 0; x < without.width(); ++x)
                                if (qGreen(without.pixel(x, y)) > 230) {
                                    lx += x + 0.5;
                                    ly += y + 0.5;
                                    ++count;
                                }
                        const QPointF square = masks::orientTransform(QSizeF(size), plain).map(
                                                   QPointF(size.width() / 4.0, size.height() / 4.0)) -
                                               QPointF(plain.crop.topLeft());
                        QVERIFY(count > 0);
                        QVERIFY2((straighten || perspective) || std::hypot(lx / count - square.x(), ly / count - square.y()) < 2.5,
                                 qPrintable(QString("landmark %1,%2 not %3,%4").arg(lx / count).arg(ly / count)
                                                .arg(square.x()).arg(square.y())));
                        const QPointF expected =
                            masks::orientTransform(QSizeF(size), plain)
                                .map(QPointF(landmark.x() * size.width(), landmark.y() * size.height())) -
                            QPointF(plain.crop.topLeft());
                        const QPointF found(sx / total, sy / total);
                        QVERIFY2(std::hypot(found.x() - expected.x(), found.y() - expected.y()) < 2.5,
                                 qPrintable(QString("rotation %1 flip %2 straighten %3 tilt %4: %5,%6 not %7,%8")
                                                .arg(rotation).arg(flip).arg(straighten).arg(perspective)
                                                .arg(found.x()).arg(found.y()).arg(expected.x()).arg(expected.y())));
                        // The landmark itself is there, and the way back finds the mask's center.
                        const QPointF back = *masks::unorientPoint(expected + QPointF(plain.crop.topLeft()), QSizeF(size), plain);
                        QVERIFY(std::hypot(back.x() - landmark.x() * size.width(), back.y() - landmark.y() * size.height()) < 1e-6);
                        // The overlay, turned and cropped as the photo is, lies over the change.
                        const QImage overlay = cropPhoto(orientPhoto(masks::overlay(masked.masks[0], size), plain),
                                                         plain.crop, canvas);
                        QVERIFY(qAlpha(overlay.pixel(qBound(0, int(expected.x()), overlay.width() - 1),
                                                     qBound(0, int(expected.y()), overlay.height() - 1))) > 100);
                    }
    }

    // Automatic masks (issue #23): a subject mask over the landmark of maskFixture, as a coverage map.
    static Adjustments::Mask subjectMask(QSize photo, QPointF center, double radius, int exposure) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Subject 1";
        mask.kind = Adjustments::Mask::Auto;
        mask.model = "test";
        mask.modelSha256 = QString(64, '0');
        const QSize size = Adjustments::Mask::coverageSize(photo);
        mask.coverage = QImage(size, QImage::Format_Grayscale8);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double dx = (x + 0.5) / size.width() - center.x(), dy = ((y + 0.5) / size.height() - center.y()) *
                                                                              size.height() / size.width();
                mask.coverage.scanLine(y)[x] = std::hypot(dx, dy) < radius ? 255 : 0;
            }
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    void autoMasksFollowTheirMapAndThePhoto() {
        // Issue #23: a subject mask's map covers the unturned photo, whatever its size, so it weighs
        // pixels as the map does, leaves the rest exactly alone, and turns, flips, and crops with the
        // photo; a map of nothing changes nothing.
        const QSize full(1200, 800);
        QCOMPARE(Adjustments::Mask::coverageSize(full), QSize(512, 341));
        QCOMPARE(Adjustments::Mask::coverageSize(QSize(300, 200)), QSize(300, 200));
        QCOMPARE(Adjustments::Mask::coverageSize(QSize(4000, 3)), QSize(512, 1));
        QCOMPARE(Adjustments::Mask::coverageSize(QSize(0, 3)), QSize());
        const QImage photo = maskFixture(full);
        const QPointF landmark(0.25, 0.25);
        Adjustments plain;
        Adjustments masked = plain;
        masked.masks = {subjectMask(full, landmark, 0.1, 80)};
        QVERIFY(masked.masks[0].valid());
        const QImage without = developPhoto(photo, plain), with = developPhoto(photo, masked);
        const QRect reach = masks::reach(masked.masks[0], full);
        QVERIFY(!reach.isEmpty() && reach.width() < full.width() / 2 && reach.contains(QPoint(300, 200)));
        QCOMPARE(maxDifference(without, with, [&](int x, int y) {
                     return masks::weightAt(masked.masks[0], full, QPointF(x + 0.5, y + 0.5)) <= 0;
                 }),
                 0);
        // Everything outside the reach weighs nothing.
        for (int y = 0; y < full.height(); y += 7)
            for (int x = 0; x < full.width(); x += 7)
                if (!reach.contains(x, y))
                    QCOMPARE(masks::weightAt(masked.masks[0], full, QPointF(x + 0.5, y + 0.5)), 0.0);
        // Beside the white landmark, inside the disc, it brightens.
        const QPoint inside(int(0.25 * full.width()) + 80, int(0.25 * full.height()));
        QVERIFY(qGreen(with.pixel(inside)) > qGreen(without.pixel(inside)) + 20);
        // A map the photo's own size weighs each pixel center by its value exactly; between centers of a
        // smaller map, bilinear.
        auto own = subjectMask(QSize(300, 200), landmark, 0.1, 80);
        for (const QPoint p : {QPoint(75, 50), QPoint(10, 10), QPoint(299, 199), QPoint(100, 60)})
            QCOMPARE(masks::weightAt(own, QSize(300, 200), QPointF(p) + QPointF(0.5, 0.5)),
                     own.coverage.pixelColor(p).red() / 255.0);
        QImage ramp(2, 1, QImage::Format_Grayscale8);
        ramp.scanLine(0)[0] = 0;
        ramp.scanLine(0)[1] = 255;
        own.coverage = ramp;
        QCOMPARE(masks::weightAt(own, QSize(200, 10), QPointF(50, 5)), 0.0);
        QCOMPARE(masks::weightAt(own, QSize(200, 10), QPointF(100, 5)), 0.5);
        QCOMPARE(masks::weightAt(own, QSize(200, 10), QPointF(150, 5)), 1.0);
        QCOMPARE(masks::weightAt(own, QSize(200, 10), QPointF(199.5, 5)), 1.0);
        // Turned, flipped, and cropped: the change stays on the landmark.
        for (int rotation = 0; rotation < 4; ++rotation)
            for (const bool flip : {false, true}) {
                Adjustments turned;
                turned.rotation = rotation;
                turned.flipHorizontal = flip;
                const QSize canvas = rotatedSize(full, rotation);
                turned.crop = QRect(QPoint(canvas.width() / 20, canvas.height() / 20), canvas * 0.9);
                Adjustments turnedMasked = turned;
                turnedMasked.masks = masked.masks;
                const QImage a = developPhoto(photo, turned), b = developPhoto(photo, turnedMasked);
                double sx = 0, sy = 0, total = 0;
                for (int y = 0; y < b.height(); ++y)
                    for (int x = 0; x < b.width(); ++x) {
                        const int change = qGreen(b.pixel(x, y)) - qGreen(a.pixel(x, y));
                        if (change > 3) {
                            sx += change * (x + 0.5);
                            sy += change * (y + 0.5);
                            total += change;
                        }
                    }
                QVERIFY(total > 0);
                const QPointF expected =
                    masks::orientTransform(QSizeF(full), turned)
                        .map(QPointF(landmark.x() * full.width(), landmark.y() * full.height())) -
                    QPointF(turned.crop.topLeft());
                QVERIFY2(std::hypot(sx / total - expected.x(), sy / total - expected.y()) < 3,
                         qPrintable(QString("rotation %1 flip %2: %3,%4 not %5,%6").arg(rotation).arg(flip)
                                        .arg(sx / total).arg(sy / total).arg(expected.x()).arg(expected.y())));
            }
        // Inverted, it reaches the whole photo; a map of nothing reaches nothing and changes nothing.
        auto inverted = masked.masks[0];
        inverted.invert = true;
        QCOMPARE(masks::reach(inverted, full), QRect(QPoint(0, 0), full));
        Adjustments empty = plain;
        empty.masks = {subjectMask(full, {5, 5}, 0.01, 80)};
        QVERIFY(masks::reach(empty.masks[0], full).isEmpty());
        QCOMPARE(developPhoto(photo, empty), without);
        // Validation: a map in another format, too large, or missing; a model or hash out of form.
        auto bad = masked.masks[0];
        bad.coverage = bad.coverage.convertToFormat(QImage::Format_RGB32);
        QVERIFY(!bad.valid());
        bad.coverage = QImage(513, 10, QImage::Format_Grayscale8);
        QVERIFY(!bad.valid());
        bad.coverage = QImage();
        QVERIFY(!bad.valid());
        bad = masked.masks[0];
        bad.model = "";
        QVERIFY(!bad.valid());
        bad = masked.masks[0];
        bad.modelSha256 = QString(64, 'G');
        QVERIFY(!bad.valid());
        bad = masked.masks[0];
        bad.select = "animals";
        QVERIFY(!bad.valid());
        // The sky (slice 2) and people (slice 3) are known selections.
        bad.select = "sky";
        QVERIFY(bad.valid());
        bad.select = "people";
        QVERIFY(bad.valid());
    }

    // A test model written to dir, as automask::Model with its file's hash.
    static automask::Model writeTestModel(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes,
                                          int side, float mean = 0, const QString &select = "subject") {
        write(dir.filePath(name), bytes);
        automask::Model model;
        model.id = name;
        model.name = name;
        model.license = "test";
        model.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        model.bytes = bytes.size();
        model.select = select;
        model.inputSize = side;
        model.input = "input_image";
        model.output = "output_image";
        model.mean = {mean, mean, mean};
        return model;
    }

    // A dark photo with a bright rectangle off center: the test model's subject.
    static QImage subjectFixture(QSize size, QRect subject) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(qRgb(20, 20, 20));
        for (int y = subject.top(); y <= subject.bottom(); ++y)
            for (int x = subject.left(); x <= subject.right(); ++x)
                image.setPixel(x, y, qRgb(235, 235, 235));
        return image;
    }

    static double coverageIoU(const QImage &coverage, QSize photo, QRect subject) {
        int both = 0, either = 0;
        for (int y = 0; y < coverage.height(); ++y)
            for (int x = 0; x < coverage.width(); ++x) {
                const QPoint at(int((x + 0.5) * photo.width() / coverage.width()),
                                int((y + 0.5) * photo.height() / coverage.height()));
                const bool found = coverage.constScanLine(y)[x] > 127, truth = subject.contains(at);
                both += found && truth;
                either += found || truth;
            }
        return either ? double(both) / either : 0;
    }

    void autoMaskRunsAModelOnThisComputer() {
        // Issue #23: a model in the list runs on the photo and its map lines up with the photo;
        // anything else (no file, a file not in the list, bad output, a broken file) is an error
        // that makes no map, and a cancel stops it.
        QTemporaryDir dir;
        const auto bright = writeTestModel(dir, "bright.onnx", onnxModel(TestModel::Brightness, 64), 64);
        const auto wrong = writeTestModel(dir, "wrong.onnx", onnxModel(TestModel::WrongShape, 64), 64);
        const auto notANumber = writeTestModel(dir, "nan.onnx", onnxModel(TestModel::NotANumber, 64), 64, 1.0f);
        QByteArray garbage(4096, '\0');
        for (int i = 0; i < garbage.size(); ++i)
            garbage[i] = char((i * 131 + 7) % 251);
        const auto broken = writeTestModel(dir, "broken.onnx", garbage, 64);
        const std::vector<automask::Model> models{bright, wrong, notANumber, broken};
        const QSize size(300, 200);
        // Off center and off the diagonal (left and low), so a flip or a transpose would show.
        const QRect subject(30, 100, 90, 80);
        const QImage photo = subjectFixture(size, subject);
        automask::Model found;
        QCOMPARE(automask::identify(dir.filePath("bright.onnx"), models, &found), automask::Status::Ok);
        QCOMPARE(found.id, QString("bright.onnx"));
        QCOMPARE(automask::identify(dir.filePath("bright.onnx"), {wrong}, &found), automask::Status::Unrecognized);
        QCOMPARE(automask::identify(dir.filePath("none.onnx"), models, &found), automask::Status::NoModel);
        {
            automask::Cancel cancel;
            const auto result = automask::select(dir.filePath("bright.onnx"), models, photo, cancel);
            QCOMPARE(result.status, automask::Status::Ok);
            QCOMPARE(result.model.id, QString("bright.onnx"));
            QCOMPARE(result.coverage.size(), size);
            QCOMPARE(result.coverage.format(), QImage::Format_Grayscale8);
            QVERIFY(result.coverage.pixelColor(75, 140).red() > 200);
            QVERIFY(result.coverage.pixelColor(250, 50).red() < 40);
            QVERIFY(result.coverage.pixelColor(140, 50).red() < 40);
            const double iou = coverageIoU(result.coverage, size, subject);
            QVERIFY2(iou > 0.85, qPrintable(QString::number(iou)));
            // As a mask, it is valid and brightens the subject only.
            Adjustments::Mask mask;
            mask.id = "1";
            mask.name = "Subject 1";
            mask.kind = Adjustments::Mask::Auto;
            mask.coverage = result.coverage;
            mask.model = result.model.id;
            mask.modelSha256 = result.model.sha256;
            QVERIFY(mask.valid());
            // A large photo's map is held to 512 pixels, the photo's shape.
            const auto large = automask::select(dir.filePath("bright.onnx"), models,
                                                subjectFixture(QSize(1500, 1000), QRect(150, 500, 450, 400)), cancel);
            QCOMPARE(large.status, automask::Status::Ok);
            QCOMPARE(large.coverage.size(), QSize(512, 341));
            QVERIFY(coverageIoU(large.coverage, QSize(1500, 1000), QRect(150, 500, 450, 400)) > 0.85);
        }
        const auto status = [&](const QString &file, const std::vector<automask::Model> &list) {
            automask::Cancel cancel;
            const auto result = automask::select(dir.filePath(file), list, photo, cancel);
            if (result.status != automask::Status::Ok)
                [&] { QVERIFY(result.coverage.isNull()); }();
            return result.status;
        };
        QCOMPARE(status("none.onnx", models), automask::Status::NoModel);
        QCOMPARE(status("bright.onnx", {wrong}), automask::Status::Unrecognized);
        QCOMPARE(status("wrong.onnx", models), automask::Status::InvalidOutput);
        QCOMPARE(status("nan.onnx", models), automask::Status::InvalidOutput);
        {
            automask::Cancel cancel;
            const auto result = automask::select(dir.filePath("broken.onnx"), models, photo, cancel);
            QCOMPARE(result.status, automask::Status::Failed);
            QVERIFY(!result.detail.isEmpty());
        }
        // A file changed after it was chosen no longer matches.
        QVERIFY(write(dir.filePath("bright.onnx"), onnxModel(TestModel::Brightness, 32)));
        QCOMPARE(status("bright.onnx", models), automask::Status::Unrecognized);
        // Canceled before it starts, or while the model runs.
        {
            const auto again = writeTestModel(dir, "bright.onnx", onnxModel(TestModel::Brightness, 64), 64);
            automask::Cancel cancel;
            cancel.cancel();
            QCOMPARE(automask::select(dir.filePath("bright.onnx"), {again}, photo, cancel).status,
                     automask::Status::Canceled);
        }
        {
            const auto slow = writeTestModel(dir, "slow.onnx", onnxModel(TestModel::Slow, 512, 400), 512);
            automask::Cancel cancel;
            QElapsedTimer timer;
            timer.start();
            // The whole run, for how long stopping may take.
            automask::Cancel none;
            QCOMPARE(automask::select(dir.filePath("slow.onnx"), {slow}, photo, none).status, automask::Status::Ok);
            const qint64 whole = timer.elapsed();
            auto running = QtConcurrent::run([&] { return automask::select(dir.filePath("slow.onnx"), {slow}, photo, cancel); });
            QTRY_VERIFY(cancel.modelRunning() || running.isFinished());
            timer.restart();
            cancel.cancel();
            const auto result = running.result();
            QCOMPARE(result.status, automask::Status::Canceled);
            QVERIFY(result.coverage.isNull());
            QVERIFY2(timer.elapsed() < whole / 2, qPrintable(QString("stopped after %1 ms of a %2 ms run")
                                                                 .arg(timer.elapsed()).arg(whole)));
        }
    }

    void autoMaskReusesItsSession() {
        // Issue #244: a model run again reuses its ONNX Runtime session instead of loading it again, from
        // any thread, while a changed file is still refused and never runs the kept session.
        automask::releaseSessions();
        QTemporaryDir dir;
        const auto bright = writeTestModel(dir, "bright.onnx", onnxModel(TestModel::Brightness, 64), 64);
        const auto other = writeTestModel(dir, "other.onnx", onnxModel(TestModel::Brightness, 32), 32);
        const auto third = writeTestModel(dir, "third.onnx", onnxModel(TestModel::WrongShape, 64), 64);
        const QImage photo = subjectFixture(QSize(300, 200), QRect(30, 100, 90, 80));
        const auto select = [&](const QString &file, const std::vector<automask::Model> &models) {
            automask::Cancel cancel;
            return automask::select(dir.filePath(file), models, photo, cancel);
        };
        const quint64 made = automask::testing::sessionsMade();
        const auto first = select("bright.onnx", {bright});
        QCOMPARE(first.status, automask::Status::Ok);
        QCOMPARE(automask::testing::sessionsMade(), made + 1);
        // Again, and from several threads at once: the same session, the same map.
        QCOMPARE(select("bright.onnx", {bright}).coverage, first.coverage);
        QList<QFuture<automask::Result>> runs;
        for (int i = 0; i < 4; ++i)
            runs.append(QtConcurrent::run([&] { return select("bright.onnx", {bright}); }));
        for (auto &run : runs)
            QCOMPARE(run.result().coverage, first.coverage);
        QCOMPARE(automask::testing::sessionsMade(), made + 1);
        // Two models are kept (Select object's encoder and decoder); a third evicts the oldest.
        QCOMPARE(select("other.onnx", {other}).status, automask::Status::Ok);
        QCOMPARE(select("bright.onnx", {bright}).status, automask::Status::Ok);
        QCOMPARE(automask::testing::sessionsMade(), made + 2);
        QCOMPARE(select("third.onnx", {third}).status, automask::Status::InvalidOutput);
        QCOMPARE(automask::testing::sessionsMade(), made + 3);
        QCOMPARE(select("bright.onnx", {bright}).status, automask::Status::Ok);
        QCOMPARE(automask::testing::sessionsMade(), made + 3);
        QCOMPARE(select("other.onnx", {other}).status, automask::Status::Ok);
        QCOMPARE(automask::testing::sessionsMade(), made + 4);
        // The file is still read and checked every time: replaced by another model, it is refused.
        QVERIFY(write(dir.filePath("bright.onnx"), onnxModel(TestModel::Brightness, 32)));
        QCOMPARE(select("bright.onnx", {bright}).status, automask::Status::Unrecognized);
        QCOMPARE(automask::testing::sessionsMade(), made + 4);
        // Released, the next run makes it again.
        automask::releaseSessions();
        QCOMPARE(select("other.onnx", {other}).status, automask::Status::Ok);
        QCOMPARE(automask::testing::sessionsMade(), made + 5);
    }

    void autoMaskNormalizesEachChannel() {
        // Issue #23 slice 2: each channel takes its own mean and deviation, in red, green, blue order
        // (skyseg's are ImageNet's). The brightness model averages the three: on a red photo, red
        // (1 - 0) / 0.5 = 2, green (0 - 0.5) / 0.5 = -1, blue 0, so a third of 1 (85). The mean
        // not divided by the deviation gives -0.5 for green and 0.5 (128); blue's values on red, 0;
        // red's for all, 2 + 0 + 0, two thirds (170).
        QTemporaryDir dir;
        auto model = writeTestModel(dir, "bright.onnx", onnxModel(TestModel::Brightness, 16), 16);
        model.mean = {0.0f, 0.5f, 0.0f};
        model.deviation = {0.5f, 0.5f, 1.0f};
        QImage photo(64, 48, QImage::Format_RGB32);
        photo.fill(qRgb(255, 0, 0));
        automask::Cancel cancel;
        const auto result = automask::select(dir.filePath("bright.onnx"), {model}, photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        for (const QPoint at : {QPoint(0, 0), QPoint(32, 24), QPoint(63, 47)})
            QVERIFY2(std::abs(result.coverage.pixelColor(at).red() - 85) <= 1,
                     qPrintable(QString::number(result.coverage.pixelColor(at).red())));
        // White: 2 + 1 + 1 = 4, a third of it held at 1.
        photo.fill(qRgb(255, 255, 255));
        const auto white = automask::select(dir.filePath("bright.onnx"), {model}, photo, cancel);
        QCOMPARE(white.status, automask::Status::Ok);
        QCOMPARE(white.coverage.pixelColor(32, 24).red(), 255);
        // Cyan: red 0, green (1 - 0.5) / 0.5 = 1, blue 1, so two thirds (170).
        photo.fill(qRgb(0, 255, 255));
        const auto blue = automask::select(dir.filePath("bright.onnx"), {model}, photo, cancel);
        QCOMPARE(blue.status, automask::Status::Ok);
        QVERIFY2(std::abs(blue.coverage.pixelColor(32, 24).red() - 170) <= 1,
                 qPrintable(QString::number(blue.coverage.pixelColor(32, 24).red())));
    }

    void skyModelFindsASyntheticSky() {
        // Issue #23 slice 2's real model, when its file is given in PHOTOLAB_SKY_MODEL (not part of
        // the repository or CI): it is the pinned skyseg, and finds the sky of a synthetic landscape
        // (a graded sky with a cloud over hills and a tree) with an IoU of at least 0.9.
        const QString path = qEnvironmentVariable("PHOTOLAB_SKY_MODEL");
        if (path.isEmpty())
            QSKIP("Set PHOTOLAB_SKY_MODEL to the skyseg model file to run this.");
        automask::Model found;
        QCOMPARE(automask::identify(path, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.id, QString("skyseg"));
        QCOMPARE(found.select, QString("sky"));
        const QSize size(1200, 800);
        QImage photo(size, QImage::Format_RGB32);
        QRandomGenerator noise(11);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double t = double(y) / size.height();
                const int n = int(noise.bounded(11)) - 5;
                photo.setPixel(x, y, qRgb(int(70 + 110 * t) + n, int(130 + 80 * t) + n, int(225 - 20 * t) + n));
            }
        // The ground: hills from 55% to 70% down, then a tree on the left reaching into the sky.
        QPainterPath ground;
        ground.moveTo(0, size.height());
        for (int x = 0; x <= size.width(); x += 10)
            ground.lineTo(x, size.height() * (0.62 + 0.07 * std::sin(x / 140.0)));
        ground.lineTo(size.width(), size.height());
        ground.closeSubpath();
        QImage truth(size, QImage::Format_Grayscale8);
        truth.fill(255);
        for (QImage *image : {&photo, &truth}) {
            QPainter painter(image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            const bool real = image == &photo;
            if (real) {
                // A cloud is sky.
                painter.setBrush(QColor(238, 240, 245));
                painter.drawEllipse(QRectF(700, 120, 260, 90));
                painter.drawEllipse(QRectF(780, 80, 160, 110));
            }
            painter.setBrush(real ? QColor(70, 105, 45) : QColor(0, 0, 0));
            painter.drawPath(ground);
            painter.setBrush(real ? QColor(85, 60, 40) : QColor(0, 0, 0));
            painter.drawRect(QRectF(230, 300, 40, 260));
            painter.setBrush(real ? QColor(40, 90, 35) : QColor(0, 0, 0));
            painter.drawEllipse(QRectF(130, 150, 240, 220));
        }
        automask::Cancel cancel;
        const auto result = automask::select(path, automask::knownModels(), photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.coverage.size(), QSize(512, 341));
        const QImage scaledTruth = truth.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int both = 0, either = 0;
        for (int y = 0; y < scaledTruth.height(); ++y)
            for (int x = 0; x < scaledTruth.width(); ++x) {
                const bool sky = result.coverage.constScanLine(y)[x] > 127, real = scaledTruth.constScanLine(y)[x] > 127;
                both += sky && real;
                either += sky || real;
            }
        const double iou = double(both) / either;
        qInfo("Sky IoU %.4f", iou);
        QVERIFY2(iou >= 0.9, qPrintable(QString::number(iou)));
    }

    void subjectModelFindsASyntheticSubject() {
        // Issue #23's real model, when its file is given in PHOTOLAB_SUBJECT_MODEL (it isn't part of
        // the repository or CI): it is the pinned model, and finds a synthetic figure on a sky and
        // grass with an IoU of at least 0.9.
        const QString path = qEnvironmentVariable("PHOTOLAB_SUBJECT_MODEL");
        if (path.isEmpty())
            QSKIP("Set PHOTOLAB_SUBJECT_MODEL to the IS-Net model file to run this.");
        automask::Model found;
        QCOMPARE(automask::identify(path, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.id, QString("isnet-general-use"));
        const QSize size(1200, 800);
        QImage photo(size, QImage::Format_RGB32);
        QRandomGenerator noise(7);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double t = double(y) / size.height();
                const int n = int(noise.bounded(15)) - 7;
                photo.setPixel(x, y, y > size.height() * 0.65
                                         ? qRgb(64 + n, 115 + n, 51 + n)
                                         : qRgb(int(115 + 76 * t) + n, int(166 + 51 * t) + n, int(242 - 102 * t) + n));
            }
        QImage truth(size, QImage::Format_Grayscale8);
        truth.fill(0);
        for (QImage *image : {&photo, &truth}) {
            QPainter painter(image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(image == &photo ? QColor(200, 60, 40) : QColor(255, 255, 255));
            painter.drawEllipse(QRectF(470, 150, 180, 180));
            painter.drawRoundedRect(QRectF(420, 320, 280, 440), 40, 40);
        }
        automask::Cancel cancel;
        const auto result = automask::select(path, automask::knownModels(), photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.coverage.size(), QSize(512, 341));
        const QImage scaledTruth = truth.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int both = 0, either = 0;
        for (int y = 0; y < scaledTruth.height(); ++y)
            for (int x = 0; x < scaledTruth.width(); ++x) {
                const bool found = result.coverage.constScanLine(y)[x] > 127,
                           real = scaledTruth.constScanLine(y)[x] > 127;
                both += found && real;
                either += found || real;
            }
        const double iou = double(both) / either;
        qInfo("Subject IoU %.4f", iou);
        QVERIFY2(iou >= 0.9, qPrintable(QString::number(iou)));
    }

    void peopleModelFindsASyntheticPerson() {
        // Issue #23 slice 3's real model, when its file is given in PHOTOLAB_PEOPLE_MODEL (it isn't
        // part of the repository or CI): it is the pinned model, and finds a drawn standing figure
        // (hair, face, shirt, arms, trousers, shoes) on a wall and floor with an IoU of at least 0.9,
        // and leaves the things beside it (a cabinet, a ball, a box) almost all out (review of #224).
        const QString path = qEnvironmentVariable("PHOTOLAB_PEOPLE_MODEL");
        if (path.isEmpty())
            QSKIP("Set PHOTOLAB_PEOPLE_MODEL to the U²-Net human segmentation model file to run this.");
        automask::Model found;
        QCOMPARE(automask::identify(path, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.id, QString("u2net_human_seg"));
        QCOMPARE(found.select, QString("people"));
        const QSize size(800, 1200);
        QImage photo(size, QImage::Format_RGB32);
        QRandomGenerator noise(11);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int n = int(noise.bounded(11)) - 5;
                photo.setPixel(x, y, y > size.height() * 0.85 ? qRgb(120 + n, 95 + n, 70 + n) : qRgb(205 + n, 200 + n, 190 + n));
            }
        QImage truth(size, QImage::Format_Grayscale8);
        truth.fill(0);
        for (QImage *image : {&photo, &truth}) {
            const bool real = image == &photo;
            QPainter painter(image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            const auto paint = [&](const QColor &color) { painter.setBrush(real ? color : QColor(255, 255, 255)); };
            // Legs and shoes, then the torso and arms, the neck, the face, and the hair.
            paint(QColor(40, 50, 90));
            painter.drawRoundedRect(QRectF(318, 640, 72, 430), 20, 20);
            painter.drawRoundedRect(QRectF(410, 640, 72, 430), 20, 20);
            paint(QColor(30, 25, 25));
            painter.drawRoundedRect(QRectF(300, 1060, 95, 40), 15, 15);
            painter.drawRoundedRect(QRectF(405, 1060, 95, 40), 15, 15);
            paint(QColor(225, 180, 150));
            painter.drawRoundedRect(QRectF(232, 330, 50, 360), 22, 22);
            painter.drawRoundedRect(QRectF(518, 330, 50, 360), 22, 22);
            painter.drawRect(QRectF(380, 250, 40, 60));
            paint(QColor(180, 40, 40));
            painter.drawRoundedRect(QRectF(290, 290, 220, 380), 40, 40);
            painter.drawRoundedRect(QRectF(232, 300, 70, 150), 25, 25);
            painter.drawRoundedRect(QRectF(498, 300, 70, 150), 25, 25);
            paint(QColor(225, 180, 150));
            painter.drawEllipse(QRectF(340, 120, 120, 150));
            paint(QColor(60, 40, 25));
            painter.drawChord(QRectF(332, 105, 136, 110), 0, 180 * 16);
            if (real) {
                painter.setBrush(QColor(40, 30, 30));
                painter.drawEllipse(QPointF(375, 190), 6, 4);
                painter.drawEllipse(QPointF(425, 190), 6, 4);
                painter.setBrush(QColor(170, 90, 90));
                painter.drawRoundedRect(QRectF(380, 228, 40, 8), 4, 4);
            }
        }
        QImage things(size, QImage::Format_Grayscale8);
        things.fill(0);
        for (QImage *image : {&photo, &things}) {
            const bool real = image == &photo;
            QPainter painter(image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(real ? QColor(220, 120, 40) : QColor(255, 255, 255));
            painter.drawRect(QRectF(40, 560, 150, 460));
            painter.setBrush(real ? QColor(40, 90, 200) : QColor(255, 255, 255));
            painter.drawEllipse(QRectF(620, 900, 130, 130));
            painter.setBrush(real ? QColor(60, 150, 70) : QColor(255, 255, 255));
            painter.drawRect(QRectF(610, 700, 150, 150));
        }
        automask::Cancel cancel;
        const auto result = automask::select(path, automask::knownModels(), photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.model.id, QString("u2net_human_seg"));
        const QImage scaledThings = things.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int thingPixels = 0, thingsFound = 0;
        for (int y = 0; y < scaledThings.height(); ++y)
            for (int x = 0; x < scaledThings.width(); ++x)
                if (scaledThings.constScanLine(y)[x] > 127) {
                    ++thingPixels;
                    thingsFound += result.coverage.constScanLine(y)[x] > 127;
                }
        qInfo("Things found %.4f", double(thingsFound) / thingPixels);
        QVERIFY2(thingsFound < thingPixels / 20, qPrintable(QString::number(thingsFound)));
        const QImage scaledTruth = truth.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int both = 0, either = 0;
        for (int y = 0; y < scaledTruth.height(); ++y)
            for (int x = 0; x < scaledTruth.width(); ++x) {
                const bool found = result.coverage.constScanLine(y)[x] > 127,
                           real = scaledTruth.constScanLine(y)[x] > 127;
                both += found && real;
                either += found || real;
            }
        const double iou = double(both) / either;
        qInfo("People IoU %.4f", iou);
        QVERIFY2(iou >= 0.9, qPrintable(QString::number(iou)));
    }

    // Select object's pair (slice 4) written to dir: the generated encoder and decoder as models of
    // part encoder and decoder.
    static std::vector<automask::Model> writeObjectModels(const QTemporaryDir &dir, float offset = 0) {
        std::vector<automask::Model> models;
        for (const auto &[part, bytes] : {std::pair<QString, QByteArray>("encoder", onnxSamEncoder()),
                                          std::pair<QString, QByteArray>("decoder", onnxSamDecoder(offset))}) {
            auto model = writeTestModel(dir, part + ".onnx", bytes, 1024, 0, "object");
            model.id = "test-sam";
            model.part = part;
            model.input = part == "encoder" ? "input_image" : "image_embeddings";
            model.output = part == "encoder" ? "image_embeddings" : "masks";
            models.push_back(model);
        }
        return models;
    }

    void objectSelectionsFindTheBox() {
        // Issue #23 slice 4: the encoder makes an embedding of the photo once, and the decoder a map
        // of what is in a box from it; each runs only the file of its part.
        QTemporaryDir dir;
        const auto models = writeObjectModels(dir);
        const QString encoder = dir.filePath("encoder.onnx"), decoder = dir.filePath("decoder.onnx");
        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(qRgb(30, 60, 90));
        automask::Cancel cancel;
        automask::Embedding embedding;
        QCOMPARE(automask::encode(encoder, models, photo, cancel, &embedding), automask::Status::Ok);
        QVERIFY(embedding.valid());
        QCOMPARE(embedding.photo, QSize(300, 200));
        QCOMPARE(embedding.encoderSha256, models[0].sha256);
        // The test encoder's embedding is the photo's mean, in 0 to 255 RGB as the real one takes.
        QVERIFY(std::abs(embedding.values.front() - 60.0f) < 0.01f && std::abs(embedding.values.back() - 60.0f) < 0.01f);
        // The box: x 0.2 to 0.6, y 0.25 to 0.75 of the photo.
        const auto result = automask::decode(decoder, models, embedding, QRectF(QPointF(0.2, 0.25), QPointF(0.6, 0.75)), cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.model.part, QString("decoder"));
        QCOMPARE(result.coverage.size(), QSize(300, 200));
        QCOMPARE(result.coverage.format(), QImage::Format_Grayscale8);
        const auto at = [&](int x, int y) { return result.coverage.pixelColor(x, y).red(); };
        QVERIFY(at(120, 100) > 250 && at(65, 55) > 250 && at(175, 145) > 250);
        QVERIFY(at(50, 100) < 5 && at(190, 100) < 5 && at(120, 40) < 5 && at(120, 160) < 5);
        // A large photo: the map is the coverage size, the box in the same place.
        QImage large(2000, 1000, QImage::Format_RGB32);
        large.fill(qRgb(200, 10, 10));
        automask::Embedding largeEmbedding;
        QCOMPARE(automask::encode(encoder, models, large, cancel, &largeEmbedding), automask::Status::Ok);
        const auto largeResult = automask::decode(decoder, models, largeEmbedding, QRectF(QPointF(0.5, 0), QPointF(1, 0.5)), cancel);
        QCOMPARE(largeResult.status, automask::Status::Ok);
        QCOMPARE(largeResult.coverage.size(), QSize(512, 256));
        QVERIFY(largeResult.coverage.pixelColor(400, 60).red() > 250 && largeResult.coverage.pixelColor(100, 60).red() < 5
                && largeResult.coverage.pixelColor(400, 200).red() < 5);
        // Each file runs only as its part: not the other's, and not through select().
        automask::Embedding none;
        QCOMPARE(automask::encode(decoder, models, photo, cancel, &none), automask::Status::Unrecognized);
        QVERIFY(!none.valid());
        QCOMPARE(automask::decode(encoder, models, embedding, QRectF(0.1, 0.1, 0.5, 0.5), cancel).status,
                 automask::Status::Unrecognized);
        QCOMPARE(automask::select(encoder, models, photo, cancel).status, automask::Status::Unrecognized);
        QCOMPARE(automask::encode(dir.filePath("missing.onnx"), models, photo, cancel, &none), automask::Status::NoModel);
        // A box outside the photo, an empty one, or no embedding: refused.
        QCOMPARE(automask::decode(decoder, models, embedding, QRectF(0.5, 0.5, 0.6, 0.6), cancel).status,
                 automask::Status::Failed);
        QCOMPARE(automask::decode(decoder, models, embedding, QRectF(0.5, 0.5, 0, 0.2), cancel).status,
                 automask::Status::Failed);
        QCOMPARE(automask::decode(decoder, models, automask::Embedding(), QRectF(0.1, 0.1, 0.5, 0.5), cancel).status,
                 automask::Status::Failed);
        // Canceled before: nothing runs.
        automask::Cancel canceled;
        canceled.cancel();
        QCOMPARE(automask::encode(encoder, models, photo, canceled, &none), automask::Status::Canceled);
        QCOMPARE(automask::decode(decoder, models, embedding, QRectF(0.1, 0.1, 0.5, 0.5), canceled).status,
                 automask::Status::Canceled);
    }

    void depthMapsComeFromTheDepthModel() {
        // Issue #25: the depth model runs on the photo, its long edge at the model's size and each
        // side a multiple of 14, and gives a map of the photo's shape at the coverage size, nearest
        // 255 and farthest 0. Only the depth model runs this way, and it only this way.
        QTemporaryDir dir;
        auto model = writeTestModel(dir, "depth.onnx", onnxDepthModel(), 518, 0, "depth");
        model.input = "pixel_values";
        model.output = "predicted_depth";
        model.mean = {0.485f, 0.456f, 0.406f};
        model.deviation = {0.229f, 0.224f, 0.225f};
        auto flat = writeTestModel(dir, "flat.onnx", onnxDepthModel(true), 518, 0, "depth");
        flat.input = model.input;
        flat.output = model.output;
        const auto subject = writeTestModel(dir, "subject.onnx", onnxModel(TestModel::Brightness, 64), 64);
        const std::vector<automask::Model> models{model, flat, subject};
        // Bright (near) at the left, dark (far) at the right, in a gradient.
        QImage photo(1200, 800, QImage::Format_RGB32);
        for (int y = 0; y < photo.height(); ++y)
            for (int x = 0; x < photo.width(); ++x) {
                const int v = 255 - x * 255 / (photo.width() - 1);
                photo.setPixel(x, y, qRgb(v, v, v));
            }
        automask::Cancel cancel;
        const auto result = automask::depth(dir.filePath("depth.onnx"), models, photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.model.id, QString("depth.onnx"));
        QCOMPARE(result.coverage.format(), QImage::Format_Grayscale8);
        QCOMPARE(result.coverage.size(), QSize(512, 341));
        QVERIFY(result.coverage.pixelColor(2, 170).red() >= 250);
        QVERIFY(result.coverage.pixelColor(509, 170).red() <= 5);
        QVERIFY(std::abs(result.coverage.pixelColor(256, 170).red() - 128) <= 6);
        // A map with no depth in it, the subject's model, and a mask's run of the depth model: refused.
        QCOMPARE(automask::depth(dir.filePath("flat.onnx"), models, photo, cancel).status, automask::Status::InvalidOutput);
        QCOMPARE(automask::depth(dir.filePath("subject.onnx"), models, photo, cancel).status, automask::Status::Unrecognized);
        QCOMPARE(automask::select(dir.filePath("depth.onnx"), models, photo, cancel).status, automask::Status::Unrecognized);
        QCOMPARE(automask::depth(dir.filePath("missing.onnx"), models, photo, cancel).status, automask::Status::NoModel);
        automask::Cancel canceled;
        canceled.cancel();
        QCOMPARE(automask::depth(dir.filePath("depth.onnx"), models, photo, canceled).status, automask::Status::Canceled);
    }

    void depthModelSeesNearAndFar() {
        // Issue #25's real model, when its file is given in PHOTOLAB_DEPTH_MODEL (it isn't part of
        // the repository or CI): the pinned file, and on a drawn scene, a near figure standing on a
        // floor that recedes to a far wall, the figure is nearer than the wall and the floor's bottom
        // nearer than its top.
        const QString path = qEnvironmentVariable("PHOTOLAB_DEPTH_MODEL");
        if (path.isEmpty())
            QSKIP("Set PHOTOLAB_DEPTH_MODEL to Depth Anything V2 Small's file to run this.");
        automask::Model found;
        QCOMPARE(automask::identify(path, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.select, QString("depth"));
        QImage photo(1200, 800, QImage::Format_RGB32);
        {
            QPainter painter(&photo);
            painter.setRenderHint(QPainter::Antialiasing);
            // A far wall, and a floor of tiles receding to it.
            painter.fillRect(QRect(0, 0, 1200, 340), QColor(170, 180, 190));
            for (int row = 0; row < 12; ++row) {
                const double y0 = 340 + 460 * std::pow(row / 12.0, 1.6), y1 = 340 + 460 * std::pow((row + 1) / 12.0, 1.6);
                for (int column = -12; column < 12; ++column) {
                    const auto at = [&](double y, int c) { return 600 + c * 40 * (1 + (y - 340) / 60); };
                    QPolygonF tile({QPointF(at(y0, column), y0), QPointF(at(y0, column + 1), y0),
                                    QPointF(at(y1, column + 1), y1), QPointF(at(y1, column), y1)});
                    painter.setBrush((row + column) % 2 ? QColor(120, 90, 60) : QColor(200, 170, 130));
                    painter.setPen(Qt::NoPen);
                    painter.drawPolygon(tile);
                }
            }
            // A figure standing near, on the floor's lower part.
            painter.setBrush(QColor(60, 70, 140));
            painter.drawEllipse(QRectF(420, 180, 110, 130));
            painter.drawRoundedRect(QRectF(390, 300, 170, 300), 40, 40);
            painter.drawRect(QRectF(410, 590, 50, 190));
            painter.drawRect(QRectF(490, 590, 50, 190));
        }
        automask::Cancel cancel;
        const auto result = automask::depth(path, automask::knownModels(), photo, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        const auto depthAt = [&](int x, int y) {
            return result.coverage.pixelColor(x * result.coverage.width() / 1200, y * result.coverage.height() / 800).red();
        };
        const int figure = depthAt(475, 420), wall = depthAt(1000, 150), near = depthAt(900, 780), far = depthAt(900, 360);
        qInfo("Figure %d, wall %d, floor near %d, far %d", figure, wall, near, far);
        QVERIFY(figure > wall + 60);
        QVERIFY(near > far + 40);
    }

    // A checkerboard of 2-pixel squares, the left half (near) red, at a depth: the map's left
    // half 255, its right half 0.
    static QImage blurFixture(QSize size, bool deep = false) {
        QImage image(size, deep ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const bool left = x < size.width() / 2;
                const int v = ((x / 2 + y / 2) % 2) ? 230 : 25;
                image.setPixelColor(x, y, left ? QColor(220, 40, 40) : QColor(v, v, v));
            }
        return image;
    }
    static Adjustments::LensBlur halfNearBlur() {
        Adjustments::LensBlur blur;
        QImage map(64, 64, QImage::Format_Grayscale8);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                map.scanLine(y)[x] = x < 32 ? 255 : 0;
        blur.map = map;
        blur.model = "test";
        blur.modelSha256 = QString(64, 'a');
        blur.amount = 100;
        blur.focus = 100;
        blur.range = 10;
        blur.transition = 30;
        return blur;
    }
    // The spread of a region's gray values: high on the checkerboard, low once blurred.
    static double spread(const QImage &image, const QRect &region) {
        double sum = 0, squares = 0;
        int count = 0;
        for (int y = region.top(); y <= region.bottom(); ++y)
            for (int x = region.left(); x <= region.right(); ++x) {
                const double v = qGray(image.pixel(x, y));
                sum += v;
                squares += v * v;
                ++count;
            }
        const double mean = sum / count;
        return std::sqrt(std::max(0.0, squares / count - mean * mean));
    }

    void lensBlurIgnoresHiddenColor() {
        // Review of #227: transparent pixels' hidden color doesn't bleed into the blur of the opaque
        // pixels beside them; all of it far and blurred, white stays white up to the edge.
        Adjustments::LensBlur blur = halfNearBlur();
        blur.map.fill(0);
        for (const bool deep : {false, true}) {
            QImage image(400, 300, deep ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
            for (int y = 0; y < 300; ++y)
                for (int x = 0; x < 400; ++x)
                    image.setPixelColor(x, y, x < 200 ? QColor(255, 255, 255) : QColor(0, 0, 0, 0));
            lensblur::apply(image, blur);
            for (const int x : {150, 190, 198, 199})
                QVERIFY2(image.pixelColor(x, 150).red() >= 250,
                         qPrintable(QString("%1 at %2: %3").arg(deep).arg(x).arg(image.pixelColor(x, 150).red())));
            QCOMPARE(image.pixelColor(300, 150).alpha(), 0);
        }
    }

    void lensBlurKeepsTheFocusSharp() {
        // Issue #25: the depth in focus stays exactly as it was, the far half blurs, a sharp subject
        // doesn't spread into the blur beside it, and nothing changes without a map or at Amount 0;
        // at 8 and 16 bits alike; and the same with a stroke that paints nothing (an erase on an empty
        // brush, slice 2), which renders by each pixel's strength instead of the map's.
        for (const int run : {0, 1, 2, 3}) {
            const bool deep = run % 2;
            const QImage before = blurFixture(QSize(400, 300), deep);
            auto blur = halfNearBlur();
            if (run >= 2)
                blur.blurBrush.strokes = {depthStroke({{0.5, 0.5}}, 0.2, 50, true)};
            QImage image = before;
            lensblur::apply(image, blur);
            const QImage shown = image.convertToFormat(QImage::Format_ARGB32), was = before.convertToFormat(QImage::Format_ARGB32);
            // The near (red) half, in focus: unchanged.
            QCOMPARE(shown.copy(0, 0, 190, 300), was.copy(0, 0, 190, 300));
            // The far half: blurred to nearly flat gray, from a spread of about 100.
            QVERIFY(spread(was, QRect(250, 50, 100, 200)) > 90);
            QVERIFY2(spread(shown, QRect(250, 50, 100, 200)) < 8, qPrintable(QString::number(spread(shown, QRect(250, 50, 100, 200)))));
            // Right of the edge, the red subject hasn't bled into the gray.
            for (const int x : {204, 210, 230}) {
                const QColor c = shown.pixelColor(x, 150);
                QVERIFY2(std::abs(c.red() - c.green()) <= 6, qPrintable(QString("%1: %2 %3").arg(x).arg(c.red()).arg(c.green())));
            }
            // Its alpha is kept.
            QCOMPARE(shown.pixelColor(300, 150).alpha(), 255);
            // Nothing at Amount 0, and nothing without a map.
            for (auto none : {blur, Adjustments::LensBlur{}}) {
                if (none.present())
                    none.amount = 0;
                QImage same = before;
                lensblur::apply(same, none);
                QCOMPARE(same, before);
            }
            // Focused on the far half instead: the near half blurs and the far one stays.
            auto far = blur;
            far.focus = 0;
            QImage swapped = before;
            lensblur::apply(swapped, far);
            const QImage swappedShown = swapped.convertToFormat(QImage::Format_ARGB32);
            QCOMPARE(swappedShown.copy(210, 0, 190, 300), was.copy(210, 0, 190, 300));
        }
    }

    void lensBlurGrowsWithDistanceFromFocus() {
        // The strength: none inside the range, then rising over the transition to full; and the
        // blur's size scales with the photo, so a preview and an export show the same blur.
        Adjustments::LensBlur blur;
        blur.focus = 50;
        blur.range = 20;
        blur.transition = 40;
        QCOMPARE(lensblur::strength(blur, 0.5), 0.0);
        QCOMPARE(lensblur::strength(blur, 0.6), 0.0);
        QVERIFY(std::abs(lensblur::strength(blur, 0.8) - 0.5) < 1e-9);
        QCOMPARE(lensblur::strength(blur, 1.0), 1.0);
        QCOMPARE(lensblur::strength(blur, 0.0), 1.0);
        blur.transition = 0;
        QCOMPARE(lensblur::strength(blur, 0.62), 1.0);
        // A half-size photo, blurred, is (nearly) the full-size one blurred, then halved.
        const auto near = halfNearBlur();
        QImage small = blurFixture(QSize(400, 300)), large = blurFixture(QSize(800, 600));
        lensblur::apply(small, near);
        lensblur::apply(large, near);
        const QImage halved = large.scaled(400, 300, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (const QPoint p : {QPoint(260, 100), QPoint(330, 200), QPoint(380, 40)})
            QVERIFY2(std::abs(qGray(halved.pixel(p)) - qGray(small.pixel(p))) <= 6,
                     qPrintable(QString("%1 %2").arg(qGray(halved.pixel(p))).arg(qGray(small.pixel(p)))));
    }

    void lensBlurTurnsAndCropsWithThePhoto() {
        // The map is in the unturned photo's frame: turned a quarter clockwise and cropped, the
        // photo's near (left) half becomes the top and stays sharp there, the far half the bottom,
        // blurred; and it renders at full size as the preview does.
        const QImage source = blurFixture(QSize(400, 300)).convertToFormat(QImage::Format_RGB32);
        Adjustments edits;
        edits.rotation = 1;
        edits.crop = QRect(20, 30, 260, 340);
        Adjustments plain = edits;
        edits.lensBlur = halfNearBlur();
        const QImage blurred = developPhoto(source, edits), sharp = developPhoto(source, plain);
        QCOMPARE(blurred.size(), QSize(260, 340));
        QCOMPARE(blurred.copy(0, 0, 260, 150).convertToFormat(QImage::Format_ARGB32),
                 sharp.copy(0, 0, 260, 150).convertToFormat(QImage::Format_ARGB32));
        QVERIFY(spread(sharp, QRect(30, 230, 200, 100)) > 90);
        QVERIFY(spread(blurred, QRect(30, 230, 200, 100)) < 8);
    }

    static Adjustments::Mask::Stroke depthStroke(std::vector<QPointF> points, double size, int feather = 0,
                                                 bool erase = false) {
        Adjustments::Mask::Stroke stroke;
        stroke.points = std::move(points);
        stroke.size = size;
        stroke.feather = feather;
        stroke.flow = 100;
        stroke.erase = erase;
        return stroke;
    }

    void lensBlurBrushesRefineTheMap() {
        // Slice 2: Focus keeps what it paints sharp, byte for byte, even far from the focus; Blur blurs
        // what it paints fully, even in focus; Erase takes back its own brush's painting; and a sharp
        // brushed edge doesn't spread into the blur around it. A radius of 0.2 half diagonals is 50 px
        // on a 400 x 300 photo.
        const QImage source = blurFixture(QSize(400, 300));
        const Adjustments::LensBlur plain = halfNearBlur();
        QImage unbrushed = source;
        lensblur::apply(unbrushed, plain);

        // Focus on the far half, around (300, 150): that disk stays as it was; far from it, blurred.
        Adjustments::LensBlur focused = plain;
        focused.focusBrush.strokes = {depthStroke({{0.75, 0.5}}, 0.2)};
        QVERIFY(focused.valid());
        QImage image = source;
        lensblur::apply(image, focused);
        QCOMPARE(image.copy(280, 130, 40, 40), source.copy(280, 130, 40, 40));
        QVERIFY(spread(image, QRect(360, 20, 30, 30)) < 8);
        QCOMPARE(image.copy(0, 0, 190, 300), source.copy(0, 0, 190, 300));

        // Blur on the near (red) half, around (100, 150): it blurs there, the red stays red, and the
        // near half far from it stays sharp.
        Adjustments::LensBlur blurred = plain;
        blurred.blurBrush.strokes = {depthStroke({{0.25, 0.5}}, 0.2)};
        image = blurFixture(QSize(400, 300));
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 200; ++x)
                if ((x / 2 + y / 2) % 2)
                    image.setPixelColor(x, y, QColor(120, 20, 20));
        const QImage checkered = image;
        lensblur::apply(image, blurred);
        QVERIFY(spread(image, QRect(85, 135, 30, 30)) < spread(checkered, QRect(85, 135, 30, 30)) / 4);
        QCOMPARE(image.copy(0, 0, 40, 40), checkered.copy(0, 0, 40, 40));

        // Erased, a brush's stroke is gone: as if never painted, near enough.
        Adjustments::LensBlur erased = focused;
        erased.focusBrush.strokes.push_back(depthStroke({{0.75, 0.5}}, 0.3, 0, true));
        image = source;
        lensblur::apply(image, erased);
        // Everywhere, the depth edge included: a stroke doesn't move the blur elsewhere (review of #229).
        int most = 0, at = 0;
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 400; ++x)
                if (const int d = std::abs(qGray(image.pixel(x, y)) - qGray(unbrushed.pixel(x, y))); d > most) {
                    most = d;
                    at = x;
                }
        QVERIFY2(most <= 1, qPrintable(QString("%1 at x %2").arg(most).arg(at)));

        // A red disk on the far half kept sharp by a Focus stroke of its size doesn't bleed: just
        // outside it the blur stays gray.
        image = source;
        {
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(220, 40, 40));
            painter.drawEllipse(QPointF(300, 150), 40, 40);
        }
        Adjustments::LensBlur disk = plain;
        disk.focusBrush.strokes = {depthStroke({{0.75, 0.5}}, 0.164)};
        lensblur::apply(image, disk);
        for (const int x : {344, 350, 360}) {
            const QColor c = image.pixelColor(x, 150);
            QVERIFY2(std::abs(c.red() - c.green()) <= 8, qPrintable(QString("%1: %2 %3").arg(x).arg(c.red()).arg(c.green())));
        }
        QCOMPARE(image.pixelColor(300, 150), QColor(220, 40, 40));
        // A thin Blur stroke, under a map pixel wide (6 px here, the 64 px map over 400), still blurs
        // what it paints (review of #229).
        Adjustments::LensBlur thin = plain;
        thin.blurBrush.strokes = {depthStroke({{0.1, 0.2}, {0.1, 0.8}}, 0.008)};
        image = checkered;
        lensblur::apply(image, thin);
        QVERIFY(spread(image, QRect(39, 100, 2, 100)) < spread(checkered, QRect(39, 100, 2, 100)) / 2);

        // At 16 bits too, and at half the size it renders the same, scaled.
        QImage deep = blurFixture(QSize(400, 300), true);
        lensblur::apply(deep, focused);
        QCOMPARE(deep.copy(280, 130, 40, 40), blurFixture(QSize(400, 300), true).copy(280, 130, 40, 40));
        QImage half = blurFixture(QSize(200, 150));
        lensblur::apply(half, focused);
        QImage full = source;
        lensblur::apply(full, focused);
        const QImage halved = full.scaled(200, 150, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QVERIFY(std::abs(spread(half, QRect(175, 5, 20, 20)) - spread(halved, QRect(175, 5, 20, 20))) < 6);
        QVERIFY(spread(half, QRect(142, 67, 16, 16)) > 60);
    }

    void lensBlurKeepsAFocusBetweenMapValues() {
        // Review of #229: with the focus between two neighboring map values (77 and 230 here, Focus 60
        // at 153), the pixels between them are sharp although neither map value is; a red line there
        // doesn't spread into the blur either side.
        Adjustments::LensBlur blur = halfNearBlur();
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                blur.map.scanLine(y)[x] = x < 32 ? 77 : 230;
        blur.focus = 60;
        blur.range = 6;
        blur.transition = 10;
        QImage image(400, 300, QImage::Format_ARGB32);
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 400; ++x) {
                const int v = ((x / 2 + y / 2) % 2) ? 200 : 60;
                image.setPixelColor(x, y, QColor(v, v, v));
            }
        for (int y = 0; y < 300; ++y)
            for (const int x : {199, 200})
                image.setPixelColor(x, y, QColor(230, 20, 20));
        lensblur::apply(image, blur);
        // The line, at depth 0.6 between them, stays.
        QCOMPARE(image.pixelColor(200, 150), QColor(230, 20, 20));
        for (const int x : {170, 185, 192, 207, 215, 230}) {
            const QColor c = image.pixelColor(x, 150);
            QVERIFY2(std::abs(c.red() - c.green()) <= 4, qPrintable(QString("%1: %2 %3").arg(x).arg(c.red()).arg(c.green())));
        }
    }

    void lensBlurBrushesTurnWithThePhoto() {
        // The strokes are in the unturned photo's frame, as the map is: turned a quarter clockwise,
        // a Focus stroke on the far half's middle, (300, 150), is shown at (150, 300), sharp.
        const QImage source = blurFixture(QSize(400, 300)).convertToFormat(QImage::Format_RGB32);
        Adjustments edits;
        edits.rotation = 1;
        const QImage sharp = developPhoto(source, edits);
        edits.lensBlur = halfNearBlur();
        edits.lensBlur.focusBrush.strokes = {depthStroke({{0.75, 0.5}}, 0.2)};
        const QImage blurred = developPhoto(source, edits);
        QCOMPARE(blurred.size(), QSize(300, 400));
        QCOMPARE(blurred.copy(130, 280, 40, 40).convertToFormat(QImage::Format_ARGB32),
                 sharp.copy(130, 280, 40, 40).convertToFormat(QImage::Format_ARGB32));
        QVERIFY(spread(blurred, QRect(20, 360, 30, 30)) < 8);
        // Cropped too: the crop's origin moves where it is shown, not what it keeps sharp.
        edits.crop = QRect(40, 100, 220, 260);
        Adjustments plainCrop = edits;
        plainCrop.lensBlur = {};
        const QImage cropped = developPhoto(source, edits), croppedSharp = developPhoto(source, plainCrop);
        QCOMPARE(cropped.size(), QSize(220, 260));
        QCOMPARE(cropped.copy(90, 180, 40, 40).convertToFormat(QImage::Format_ARGB32),
                 croppedSharp.copy(90, 180, 40, 40).convertToFormat(QImage::Format_ARGB32));
        QVERIFY(spread(cropped, QRect(10, 225, 30, 30)) < 8);
    }

    void objectModelFindsASyntheticObject() {
        // Issue #23 slice 4's real models, when their files are given in PHOTOLAB_OBJECT_ENCODER and
        // PHOTOLAB_OBJECT_DECODER (they aren't part of the repository or CI): they are the pinned
        // files, and a box around a drawn vase on a table, with a ball beside it inside the box's
        // reach but outside the box, selects the vase with an IoU of at least 0.85 and the ball not.
        const QString encoder = qEnvironmentVariable("PHOTOLAB_OBJECT_ENCODER"),
                      decoder = qEnvironmentVariable("PHOTOLAB_OBJECT_DECODER");
        if (encoder.isEmpty() || decoder.isEmpty())
            QSKIP("Set PHOTOLAB_OBJECT_ENCODER and PHOTOLAB_OBJECT_DECODER to MobileSAM's files to run this.");
        automask::Model found;
        QCOMPARE(automask::identify(encoder, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.part, QString("encoder"));
        QCOMPARE(automask::identify(decoder, automask::knownModels(), &found), automask::Status::Ok);
        QCOMPARE(found.part, QString("decoder"));
        const QSize size(1200, 800);
        QImage photo(size, QImage::Format_RGB32);
        QRandomGenerator noise(5);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int n = int(noise.bounded(9)) - 4;
                photo.setPixel(x, y, y > 560 ? qRgb(140 + n, 100 + n, 60 + n) : qRgb(215 + n, 210 + n, 195 + n));
            }
        QImage truth(size, QImage::Format_Grayscale8), ball(size, QImage::Format_Grayscale8);
        truth.fill(0);
        ball.fill(0);
        for (QImage *image : {&photo, &truth, &ball}) {
            QPainter painter(image);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            const QColor white(255, 255, 255), none(0, 0, 0, 0);
            // The vase: a body and a neck.
            painter.setBrush(image == &photo ? QColor(40, 90, 160) : image == &truth ? white : none);
            painter.drawEllipse(QRectF(420, 300, 220, 300));
            painter.drawRoundedRect(QRectF(490, 200, 80, 140), 20, 20);
            // The ball beside it.
            painter.setBrush(image == &photo ? QColor(200, 60, 40) : image == &ball ? white : none);
            painter.drawEllipse(QRectF(720, 470, 140, 140));
        }
        automask::Cancel cancel;
        automask::Embedding embedding;
        QCOMPARE(automask::encode(encoder, automask::knownModels(), photo, cancel, &embedding), automask::Status::Ok);
        const QRectF box(QPointF(390 / 1200.0, 180 / 800.0), QPointF(670 / 1200.0, 625 / 800.0));
        const auto result = automask::decode(decoder, automask::knownModels(), embedding, box, cancel);
        QCOMPARE(result.status, automask::Status::Ok);
        QCOMPARE(result.model.id, QString("mobilesam"));
        const QImage scaledTruth = truth.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage scaledBall = ball.scaled(result.coverage.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int both = 0, either = 0, ballPixels = 0, ballFound = 0;
        for (int y = 0; y < scaledTruth.height(); ++y)
            for (int x = 0; x < scaledTruth.width(); ++x) {
                const bool found = result.coverage.constScanLine(y)[x] > 127, real = scaledTruth.constScanLine(y)[x] > 127;
                both += found && real;
                either += found || real;
                if (scaledBall.constScanLine(y)[x] > 127) {
                    ++ballPixels;
                    ballFound += found;
                }
            }
        const double iou = double(both) / either;
        qInfo("Object IoU %.4f, ball found %.4f", iou, double(ballFound) / ballPixels);
        QVERIFY2(iou >= 0.85, qPrintable(QString::number(iou)));
        QVERIFY(ballFound < ballPixels / 20);
    }

    void knownModelsNameTheirTrainingData() {
        // Each model's weights are permissively licensed, but trained on data whose terms limit it
        // to non-commercial use, so the app names that data beside the license (issue #23 slice 3).
        const auto &models = automask::knownModels();
        QCOMPARE(int(models.size()), 6);
        QStringList selects, parts;
        for (const auto &model : models) {
            selects << model.select;
            parts << model.part;
            QVERIFY2(model.training.contains("non-commercial"), qPrintable(model.id));
        }
        QCOMPARE(selects, (QStringList{"subject", "sky", "people", "object", "object", "depth"}));
        // Select object's two files (slice 4), the same model.
        QCOMPARE(parts, (QStringList{"", "", "", "encoder", "decoder", ""}));
        // Lens blur's depth model (issue #25).
        QCOMPARE(models[5].id, QString("depth-anything-v2-small"));
        QCOMPARE(models[5].bytes, qint64(99060839));
        QCOMPARE(models[5].license, QString("Apache-2.0"));
        QCOMPARE(models[5].input, QString("pixel_values"));
        QCOMPARE(models[5].output, QString("predicted_depth"));
        QCOMPARE(models[3].id, QString("mobilesam"));
        QCOMPARE(models[4].id, QString("mobilesam"));
        QCOMPARE(models[3].bytes, qint64(28157093));
        QCOMPARE(models[4].bytes, qint64(16501323));
        QCOMPARE(models[2].license, QString("Apache-2.0"));
        QCOMPARE(models[2].bytes, qint64(175997641));
        QCOMPARE(models[2].mean, (std::array<float, 3>{0.485f, 0.456f, 0.406f}));
    }

    void lensBlurIsNeverPastedOrInPresets() {
        // Issue #25: a depth map belongs to its photo, so no paste or preset group copies it, and
        // pasting everything keeps the target's own.
        Adjustments source, target;
        source.lensBlur = halfNearBlur();
        // Its brushes (slice 2) with it.
        source.lensBlur.focusBrush.strokes = {depthStroke({{0.5, 0.5}}, 0.1)};
        target.lensBlur = halfNearBlur();
        target.lensBlur.amount = 20;
        for (const auto &group : editfields::groups())
            QVERIFY(!group.fields.contains("lensBlur"));
        const QStringList fields = editfields::all();
        const QSet<QString> everything(fields.begin(), fields.end());
        const Adjustments pasted = editfields::apply(target, QSize(400, 300), source, QSize(400, 300), everything);
        QVERIFY(pasted.lensBlur == target.lensBlur);
        const Adjustments none = editfields::apply(Adjustments{}, QSize(400, 300), source, QSize(400, 300), everything);
        QVERIFY(!none.lensBlur.present());
        QVERIFY(!none.lensBlur.brushed() && !pasted.lensBlur.brushed());
    }

    void masksPasteAndStayOutOfPresets() {
        const auto &groups = editfields::groups();
        const auto group = std::find_if(groups.begin(), groups.end(), [](const auto &g) { return QByteArray(g.key) == "masks"; });
        QVERIFY(group != groups.end());
        QCOMPARE(group->fields, QStringList{"masks"});
        QVERIFY(!group->inPresets);
        QVERIFY(editfields::all().contains("masks"));
        Adjustments source, target;
        source.masks = {radialMask({0.3, 0.6}, 0.2, 40)};
        source.values[Adjustments::Exposure] = 50;
        target.rotation = 1;
        const auto pasted = editfields::apply(target, QSize(60, 40), source, QSize(90, 40), editfields::fieldsOf({"masks"}));
        QCOMPARE(pasted.masks, source.masks);
        QCOMPARE(pasted.values[Adjustments::Exposure], 0);
        QCOMPARE(pasted.rotation, 1);
        QVERIFY(editfields::apply(source, QSize(60, 40), target, QSize(60, 40), editfields::fieldsOf({"tone"})).masks ==
                source.masks);
    }

    void autoToneMixerAndDngIgnoreOrRefuseMasks() {
        QImage shown(120, 80, QImage::Format_ARGB32);
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x)
                shown.setPixel(x, y, qRgb(30 + x, 40 + y, 90));
        Adjustments plain, masked;
        masked.masks = {radialMask({0.5, 0.5}, 0.3, -80)};
        const auto a = autoTone(shown, plain), b = autoTone(shown, masked);
        QVERIFY(a && b);
        QCOMPARE(b->values, a->values);
        QCOMPARE(b->masks, masked.masks);
        QCOMPARE(mixerInput(shown, masked), mixerInput(shown, plain));
        QTemporaryDir dir;
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng")));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("out.dng"), masked, QSize(64, 48), false).status),
                 int(RawDngStatus::Failed));
        QCOMPARE(int(writeRawDngExport(dir.filePath("camera.dng"), dir.filePath("out.dng"), masked, QSize(64, 48), false,
                                       std::nullopt, nullptr, nullptr)),
                 int(ExportResult::DngMasked));
        QVERIFY(!QFileInfo::exists(dir.filePath("out.dng")));
        // Masks from a newer Photo Lab are refused too (maintainer decision, December 14, 2026).
        Adjustments newer;
        newer.unknownMasks = R"({"list":[],"version":3})";
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("out.dng"), newer, QSize(64, 48), false).status),
                 int(RawDngStatus::Failed));
        QCOMPARE(int(writeRawDngExport(dir.filePath("camera.dng"), dir.filePath("out.dng"), newer, QSize(64, 48), false,
                                       std::nullopt, nullptr, nullptr)),
                 int(ExportResult::MasksUnknown));
        QVERIFY(!QFileInfo::exists(dir.filePath("out.dng")));
        QCOMPARE(int(writeRawDng(dir.filePath("camera.dng"), dir.filePath("out.dng"), Adjustments{}, QSize(64, 48), false).status),
                 int(RawDngStatus::Written));
    }

    void maskValidation() {
        auto mask = radialMask({0.5, 0.5}, 0.2, 10);
        QVERIFY(mask.valid());
        for (const auto &broken : std::vector<std::function<void(Adjustments::Mask &)>>{
                 [](auto &m) { m.id = ""; }, [](auto &m) { m.id = "a b"; }, [](auto &m) { m.name = ""; },
                 [](auto &m) { m.name = " padded"; }, [](auto &m) { m.name = QString(65, 'x'); },
                 [](auto &m) { m.name = "tab\there"; }, [](auto &m) { m.radiusX = 0; },
                 [](auto &m) { m.radiusY = 5; }, [](auto &m) { m.angle = 181; }, [](auto &m) { m.feather = 101; },
                 [](auto &m) { m.center = {3, 0}; }, [](auto &m) { m.local[3] = 101; },
                 [](auto &m) { m.center = {qQNaN(), 0.5}; }}) {
            auto bad = mask;
            broken(bad);
            QVERIFY(!bad.valid());
        }
        auto linear = linearMask({0.5, 0.5}, {0.5, 0.5}, 10);
        QVERIFY(!linear.valid());
        linear.end = {0.5, 0.6};
        QVERIFY(linear.valid());
        // Only the kind's own geometry counts.
        auto moved = linear;
        moved.center = {0.1, 0.1};
        QVERIFY(moved == linear);
    }

    static std::shared_ptr<const CubeLut> &testLut() {
        static std::shared_ptr<const CubeLut> lut;
        return lut;
    }
    static std::shared_ptr<const CubeLut> resolveTestLut(const Adjustments::LookChoice &) { return testLut(); }

    void deferredLookDoesNotPoisonTheLayerCache() {
        // A look the preview hasn't read yet develops a layer without it; once read, the layer must
        // develop again with it, or the mask would take the look off under it (review of #211).
        auto lut = std::make_shared<CubeLut>();
        lut->size = 2;
        for (int b = 0; b < 2; ++b)
            for (int g = 0; g < 2; ++g)
                for (int r = 0; r < 2; ++r)
                    lut->values << float(1 - r) << float(1 - g) << float(1 - b);
        const QImage photo = maskFixture(QSize(300, 200));
        Adjustments edits;
        edits.look = {"abc.cube", "Invert", 100};
        edits.masks = {radialMask({0.5, 0.5}, 0.4, 50, 20)};
        setLookResolver(&resolveTestLut);
        const auto restore = qScopeGuard([] {
            setLookResolver(nullptr);
            testLut() = nullptr;
            masks::clearCache();
        });
        const masks::CacheLayers caching;
        masks::clearCache();
        testLut() = nullptr;  // not read yet, or missing
        developBasePhoto(photo, edits);
        testLut() = lut;      // read now
        const QImage cached = developBasePhoto(photo, edits);
        masks::clearCache();
        const QImage fresh = developBasePhoto(photo, edits);
        QCOMPARE(maxDifference(cached, fresh, [](int, int) { return true; }), 0);
        // A changed look file (another table under the same choice) develops again too.
        auto changed = std::make_shared<CubeLut>(*lut);
        for (auto &value : changed->values)
            value = value * 0.5f + 0.25f;
        testLut() = changed;
        const QImage again = developBasePhoto(photo, edits);
        masks::clearCache();
        QCOMPARE(maxDifference(again, developBasePhoto(photo, edits), [](int, int) { return true; }), 0);
    }

    void layerCacheKeysOnEverythingTheLayerDevelopsWith() {
        // Each change to what a layer develops from develops it again: a cached layer from before
        // the change gives exactly what an empty cache does.
        QImage photo = maskFixture(QSize(300, 200));
        // A blue band under the mask, for the sampled color.
        for (int y = 80; y < 120; ++y)
            for (int x = 60; x < 240; ++x)
                photo.setPixel(x, y, qRgb(60, 120, 200));
        Adjustments base;
        base.values[Adjustments::Contrast] = 10;
        auto mask = radialMask({0.45, 0.5}, 0.35, 40, 30);
        mask.local[Adjustments::Mask::LocalSaturation] = 40;
        base.masks = {mask};
        const auto lens = canonZoomAt(24);
        std::vector<std::pair<QString, std::function<void(Adjustments &)>>> changes{
            {"exposure", [](Adjustments &e) { e.values[Adjustments::Exposure] = 80; }},
            {"temperature", [](Adjustments &e) { e.values[Adjustments::Temperature] = 30; }},
            {"distortion", [](Adjustments &e) { e.values[Adjustments::LensDistortion] = 40; }},
            {"curves", [](Adjustments &e) { e.curves[0] = {QPoint(0, 0), QPoint(128, 170), QPoint(255, 255)}; }},
            {"sampled colors", [](Adjustments &e) {
                 Adjustments::SampledColor color;
                 color.hue = 213, color.saturation = 70, color.value = 78, color.width = 30, color.luminanceShift = 40, color.saturationShift = -60;
                 e.sampledColors = {color};
             }},
            {"mask local", [](Adjustments &e) { e.masks[0].local[Adjustments::Mask::LocalExposure] = 60; }},
        };
        if (lens.valid())
            changes.push_back({"lens profile", [lens](Adjustments &e) { e.lensProfile = lens; }});
        const masks::CacheLayers caching;
        const auto restore = qScopeGuard([] { masks::clearCache(); });
        for (const auto &[name, change] : changes) {
            masks::clearCache();
            developBasePhoto(photo, base);
            Adjustments changed = base;
            change(changed);
            QVERIFY2(!(changed == base), qPrintable(name));
            const QImage cached = developBasePhoto(photo, changed);
            masks::clearCache();
            const QImage fresh = developBasePhoto(photo, changed);
            QVERIFY2(maxDifference(cached, fresh, [](int, int) { return true; }) == 0, qPrintable(name));
        }
        // Moving the mask, turning, or cropping reuses the layer.
        masks::clearCache();
        developBasePhoto(photo, base);
        QCOMPARE(masks::cachedLayerCount(), 1);
        Adjustments moved = base;
        moved.masks[0].center = {0.4, 0.45};
        moved.rotation = 1;
        moved.values[Adjustments::Vignette] = -30;
        developBasePhoto(photo, moved);
        QCOMPARE(masks::cachedLayerCount(), 1);
    }

    void onlyThePreviewCachesLayers() {
        // Exports, thumbnails, and stored previews develop without caching, so they can't push the
        // preview's layers out.
        const QImage photo = maskFixture(QSize(300, 200));
        Adjustments edits;
        edits.masks = {radialMask({0.5, 0.5}, 0.3, 40)};
        masks::clearCache();
        developBasePhoto(photo, edits);
        developPhoto(photo, edits, true);
        QCOMPARE(masks::cachedLayerCount(), 0);
        {
            const masks::CacheLayers caching;
            developBasePhoto(photo, edits);
        }
        QCOMPARE(masks::cachedLayerCount(), 1);
        developBasePhoto(maskFixture(QSize(200, 300)), edits);
        QCOMPARE(masks::cachedLayerCount(), 1);
        masks::clearCache();
    }

    void partialAreaMatchesWholeLayer() {
        // Above maxCachedPixels, or outside the preview, a mask develops only its reach: the same
        // pixels as blending a whole developed layer, at 8 and 16 bits, for each kind and inverted.
        const QSize size(2400, 1800);
        QVERIFY(qint64(size.width()) * size.height() > masks::maxCachedPixels);
        const QImage photo = maskFixture(size);
        for (const bool deep : {false, true})
            for (int variant = 0; variant < 16; ++variant) {
                Adjustments plain;
                plain.values[Adjustments::Contrast] = 10;
                Adjustments::Mask m;
                if (variant == 0)
                    m = radialMask({0.3, 0.4}, 0.2, 60, 70);
                if (variant == 1)
                    m = radialMask({0.3, 0.4}, 0.2, 60, 70), m.invert = true;
                if (variant == 2)
                    m = radialMask({0.6, 0.5}, 0.3, -50, 30), m.radiusY = 0.08, m.angle = 37;
                if (variant == 3)
                    m = linearMask({0.2, 0.1}, {0.5, 0.7}, 40);
                if (variant == 4)
                    m = linearMask({0.2, 0.1}, {0.5, 0.7}, 40), m.invert = true;
                // Brushes (slice 2): the reach holds every paint stroke, an erase stroke past it too.
                if (variant >= 5)
                    m = brushMask({brushStroke({{0.1, 0.8}, {0.3, 0.6}, {0.35, 0.65}}, 0.05, 60, 80),
                                   brushStroke({{0.7, 0.2}}, 0.02, 0, 100), brushStroke({{0.3, 0.6}, {0.9, 0.9}}, 0.04, 30, 60, true)},
                                  40),
                    m.invert = variant == 6;
                // Range masks (slice 3) reach the whole photo.
                if (variant == 7)
                    m = luminanceMask(55, 75, 10, 20, 40);
                if (variant == 8)
                    m = colorMask({masks::labOf(0.3, 0.3, 0.33)}, 30, 40), m.invert = true;
                // Combined (slice 4): added, a union's reach; subtracted, the first's; intersected,
                // the first's narrowed; with parts inverted, and the whole mask inverted.
                if (variant == 9)
                    m = combined(radialMask({0.3, 0.4}, 0.15, 60, 70), {part(Adjustments::Mask::Add, radialMask({0.7, 0.6}, 0.1, 0))});
                if (variant == 10)
                    m = combined(radialMask({0.3, 0.4}, 0.25, 60, 70),
                                 {part(Adjustments::Mask::Subtract, linearMask({0.3, 0.3}, {0.3, 0.45}, 0))});
                if (variant == 11)
                    m = combined(linearMask({0.2, 0.1}, {0.5, 0.7}, 40),
                                 {part(Adjustments::Mask::Intersect, radialMask({0.3, 0.3}, 0.15, 0, 40))});
                if (variant == 12)
                    m = combined(brushMask({brushStroke({{0.1, 0.8}, {0.4, 0.5}}, 0.08, 60, 80)}, 40),
                                 {part(Adjustments::Mask::Intersect, luminanceMask(55, 75, 10, 20, 0)),
                                  part(Adjustments::Mask::Subtract, radialMask({0.25, 0.6}, 0.05, 0), true)});
                if (variant == 13)
                    m = combined(radialMask({0.3, 0.4}, 0.2, 60, 70), {part(Adjustments::Mask::Add, linearMask({0.2, 0.9}, {0.2, 0.7}, 0))}),
                    m.partInvert = true;
                if (variant == 14)
                    m = combined(radialMask({0.3, 0.4}, 0.15, 60, 70),
                                 {part(Adjustments::Mask::Intersect, radialMask({0.35, 0.4}, 0.15, 0, 70))}),
                    m.invert = true;
                // One part inverted alone: the mask's reach is its part's inverted.
                if (variant == 15)
                    m = radialMask({0.3, 0.4}, 0.2, 60, 70), m.partInvert = true;
                if (variant >= 9 && variant != 13 && variant != 14 && variant != 15)
                    QVERIFY2(masks::reach(m, size).width() < size.width() * 3 / 4, qPrintable(QString::number(variant)));
                m.local[Adjustments::Mask::LocalSaturation] = 30;
                Adjustments masked = plain;
                masked.masks = {m};
                const QImage got = developBasePhoto(photo, masked, deep);
                const QImage base = developBasePhoto(photo, plain, deep);
                const QImage layer = developBasePhoto(photo, masks::localEdits(plain, m), deep);
                QImage expected = base;
                masks::blend(expected, base, layer, QPoint(0, 0), expected.rect(), m);
                const int diff = maxDifference(got, expected, [](int, int) { return true; });
                QVERIFY2(diff == 0, qPrintable(QString("deep %1 variant %2 diff %3").arg(deep).arg(variant).arg(diff)));
            }
    }

    // A mask's part (slice 4): mask's component, added, subtracted, or intersected.
    static Adjustments::Mask::Part part(Adjustments::Mask::Mode mode, const Adjustments::Mask &mask, bool invert = false) {
        Adjustments::Mask::Part p;
        p.mode = mode;
        p.invert = invert;
        p.component = mask;
        return p;
    }
    static Adjustments::Mask combined(Adjustments::Mask first, std::vector<Adjustments::Mask::Part> more) {
        first.moreParts = std::move(more);
        return first;
    }

    static Adjustments::Mask luminanceMask(int low, int high, int lowSmoothness, int highSmoothness, int exposure) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Luminance 1";
        mask.kind = Adjustments::Mask::Luminance;
        mask.low = low;
        mask.high = high;
        mask.lowSmoothness = lowSmoothness;
        mask.highSmoothness = highSmoothness;
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    static Adjustments::Mask colorMask(std::vector<Adjustments::Mask::LabColor> samples, int amount, int exposure) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Color 1";
        mask.kind = Adjustments::Mask::Color;
        mask.samples = std::move(samples);
        mask.amount = amount;
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    // L* of an 8-bit sRGB gray.
    static double grayLightness(int level) { return masks::labOf(level / 255.0, level / 255.0, level / 255.0).l; }

    void labOfKnownColors() {
        // Range masks' color space (slice 3): CIE Lab, D65, of sRGB as encoded.
        const auto near = [](Adjustments::Mask::LabColor got, double l, double a, double b) {
            return std::abs(got.l - l) < 0.05 && std::abs(got.a - a) < 0.05 && std::abs(got.b - b) < 0.05;
        };
        QVERIFY(near(masks::labOf(1, 1, 1), 100, 0, 0));
        QVERIFY(near(masks::labOf(0, 0, 0), 0, 0, 0));
        QVERIFY(near(masks::labOf(1, 0, 0), 53.24, 80.09, 67.20));
        QVERIFY(near(masks::labOf(0, 1, 0), 87.73, -86.18, 83.18));
        QVERIFY(near(masks::labOf(0, 0, 1), 32.30, 79.19, -107.86));
        QVERIFY(near(masks::labOf(0.5, 0.5, 0.5), 53.39, 0, 0));
        // And back, within a level.
        for (const QColor c : {QColor(200, 30, 40), QColor(20, 140, 220), QColor(128, 128, 128), QColor(250, 240, 10)}) {
            const QColor back = masks::colorOf(masks::labOf(c.redF(), c.greenF(), c.blueF()));
            QVERIFY2(std::abs(back.red() - c.red()) <= 1 && std::abs(back.green() - c.green()) <= 1 &&
                         std::abs(back.blue() - c.blue()) <= 1,
                     qPrintable(back.name()));
        }
    }

    void rangeMasksLeaveOutsidePixelsAlone() {
        // Acceptance (slice 3): pixels outside the selected range stay as they were, in a preview
        // and in an export, 8 and 16 bits, at a preview size and past the cached size.
        for (const QSize size : {QSize(600, 400), QSize(2400, 1800)})
            for (const bool deep : {false, true}) {
                QImage photo = maskFixture(size);
                // A red and a blue patch beside the grays.
                for (int y = size.height() / 2; y < size.height() * 3 / 4; ++y)
                    for (int x = 0; x < size.width() / 2; ++x)
                        photo.setPixel(x, y, x < size.width() / 4 ? qRgb(200, 40, 40) : qRgb(40, 60, 200));
                Adjustments plain;
                plain.values[Adjustments::Contrast] = 15;
                const QImage without = developBasePhoto(photo, plain, deep);
                const QImage base8 = developBasePhoto(photo, plain, false);
                const auto lightness = [&](int x, int y) {
                    const QColor c = base8.pixelColor(x, y);
                    return masks::labOf(c.redF(), c.greenF(), c.blueF()).l;
                };
                for (int kind = 0; kind < 2; ++kind) {
                    Adjustments masked = plain;
                    masked.masks = {kind == 0 ? luminanceMask(65, 100, 5, 0, 60)
                                              : colorMask({masks::labOf(200 / 255.0, 40 / 255.0, 40 / 255.0)}, 20, 60)};
                    masked.masks[0].local[Adjustments::Mask::LocalSaturation] = 30;
                    QImage preview, exported = developBasePhoto(photo, masked, deep);
                    {
                        const masks::CacheLayers caching;
                        preview = developBasePhoto(photo, masked, deep);
                    }
                    masks::clearCache();
                    // Outside: L* below 60 (5 below Low, past its smoothness), or not red.
                    const auto outside = [&](int x, int y) {
                        if (kind == 0)
                            return lightness(x, y) < 59.5;
                        const QRgb p = photo.pixel(x, y);
                        return !(qRed(p) == 200 && qGreen(p) == 40);
                    };
                    const auto inside = [&](int x, int y) {
                        if (kind == 0)
                            return lightness(x, y) > 66;
                        const QRgb p = photo.pixel(x, y);
                        return qRed(p) == 200 && qGreen(p) == 40;
                    };
                    for (const QImage &got : {preview, exported}) {
                        QCOMPARE(maxDifference(got, without, outside), 0);
                        QVERIFY2(maxDifference(got, without, inside) > 20,
                                 qPrintable(QString("kind %1 deep %2").arg(kind).arg(deep)));
                    }
                    QCOMPARE(maxDifference(preview, exported, [](int, int) { return true; }), 0);
                }
            }
    }

    void luminanceSmoothnessFallsOffMonotonically() {
        // Full weight from Low to High, falling smoothly and monotonically to 0 over each end's
        // smoothness; a wider smoothness never weighs a pixel less.
        QImage ramp(256, 1, QImage::Format_ARGB32);
        for (int x = 0; x < 256; ++x)
            ramp.setPixel(x, 0, qRgb(x, x, x));
        const auto weights = [&](const Adjustments::Mask &mask) {
            std::vector<double> w;
            for (int x = 0; x < 256; ++x)
                w.push_back(masks::weightAt(mask, ramp.size(), {x + 0.5, 0.5}, ramp));
            return w;
        };
        std::vector<double> previous(256, 0.0);
        for (const int smoothness : {0, 10, 25, 50, 100}) {
            const auto mask = luminanceMask(40, 60, smoothness, smoothness, 10);
            const auto w = weights(mask);
            for (int x = 0; x < 256; ++x) {
                const double l = grayLightness(x);
                if (l >= 40 && l <= 60)
                    QCOMPARE(w[x], 1.0);
                if (l < 40 - smoothness || l > 60 + smoothness)
                    QCOMPARE(w[x], 0.0);
                QVERIFY(w[x] >= previous[x]);
                // Rising to Low, falling past High.
                if (x > 0 && l < 40)
                    QVERIFY(w[x] >= w[x - 1]);
                if (x > 0 && l > 60)
                    QVERIFY(w[x] <= w[x - 1]);
            }
            if (smoothness > 0 && smoothness <= 50) {
                // Halfway down the fade, about half.
                const auto half = std::find_if(w.begin(), w.end(), [](double v) { return v >= 0.5; });
                QVERIFY(std::abs(grayLightness(int(half - w.begin())) - (40 - smoothness / 2.0)) < 1.5);
            }
            previous = w;
        }
        // Each end on its own.
        const auto w = weights(luminanceMask(40, 60, 0, 30, 10));
        for (int x = 0; x < 256; ++x) {
            const double l = grayLightness(x);
            if (l < 40)
                QCOMPARE(w[x], 0.0);
            if (l > 61 && l < 89)
                QVERIFY(w[x] > 0 && w[x] < 1);
        }
        // Inverted, the rest.
        auto inverted = luminanceMask(40, 60, 0, 0, 10);
        inverted.invert = true;
        QCOMPARE(masks::weightAt(inverted, ramp.size(), {128.5, 0.5}, ramp), 0.0);
        QCOMPARE(masks::weightAt(inverted, ramp.size(), {250.5, 0.5}, ramp), 1.0);
        // No photo to weigh, no weight.
        QCOMPARE(masks::weightAt(luminanceMask(0, 100, 0, 0, 10), ramp.size(), {128.5, 0.5}), 0.0);
    }

    void colorRangeSelectsMatchingHues() {
        // A sample selects its own color and those near it, not other hues, nor grays of its lightness.
        const std::vector<QRgb> colors{qRgb(200, 40, 40),  qRgb(190, 50, 45),  qRgb(40, 160, 60), qRgb(40, 60, 200),
                                       qRgb(120, 120, 120), qRgb(200, 200, 40), qRgb(230, 120, 30), qRgb(100, 20, 20)};
        QImage swatches(int(colors.size()), 1, QImage::Format_ARGB32);
        for (int i = 0; i < int(colors.size()); ++i)
            swatches.setPixel(i, 0, colors[i]);
        const auto weight = [&](const Adjustments::Mask &mask, int i) {
            return masks::weightAt(mask, swatches.size(), {i + 0.5, 0.5}, swatches);
        };
        const auto red = masks::labOf(200 / 255.0, 40 / 255.0, 40 / 255.0);
        const auto mask = colorMask({red}, 30, 20);
        QCOMPARE(weight(mask, 0), 1.0);
        QCOMPARE(weight(mask, 1), 1.0);
        for (int i : {2, 3, 4, 5, 6})
            QVERIFY2(weight(mask, i) == 0, qPrintable(QString::number(i)));
        // A darker red is partly in at this amount, more in a wider one, and orange joins only then.
        QVERIFY(weight(mask, 7) < 0.5);
        const auto wide = colorMask({red}, 100, 20);
        QVERIFY(weight(wide, 7) > 0.5);
        QVERIFY(weight(wide, 6) > 0);
        QCOMPARE(weight(wide, 3), 0.0);
        // The weight falls with distance from the sample, and more samples add their own.
        for (int amount = 0; amount <= 100; amount += 10)
            QVERIFY(weight(colorMask({red}, amount, 20), 7) <= weight(colorMask({red}, amount + 10, 20), 7) + 1e-12);
        const auto two = colorMask({red, masks::labOf(40 / 255.0, 60 / 255.0, 200 / 255.0)}, 30, 20);
        QCOMPARE(weight(two, 3), 1.0);
        QCOMPARE(weight(two, 2), 0.0);
        // None, nothing.
        QCOMPARE(weight(colorMask({}, 50, 20), 0), 0.0);
        // The distance: in Lab with L* counted at half, full weight within half the reach and none
        // past it, the reach 2 + amount / 2.
        auto pixel = masks::labOf(200 / 255.0, 40 / 255.0, 40 / 255.0);
        QImage one(1, 1, QImage::Format_ARGB32);
        one.setPixel(0, 0, qRgb(200, 40, 40));
        const auto at = [&](Adjustments::Mask::LabColor sample, int amount) {
            return masks::weightAt(colorMask({sample}, amount, 20), one.size(), {0.5, 0.5}, one);
        };
        for (const int amount : {0, 30, 100}) {
            const double reach = 2 + amount / 2.0;
            auto shifted = pixel;
            shifted.a += reach / 2 - 0.05;
            QVERIFY(at(shifted, amount) > 0.999);
            shifted.a = pixel.a + reach + 0.05;
            QCOMPARE(at(shifted, amount), 0.0);
            shifted.a = pixel.a + reach * 0.75;
            const double middle = at(shifted, amount);
            QVERIFY2(std::abs(middle - 0.5) < 0.01, qPrintable(QString::number(middle)));
            shifted = pixel;
            shifted.l += reach * 1.5;
            QVERIFY(std::abs(at(shifted, amount) - middle) < 0.01);
            shifted = pixel;
            shifted.b -= reach * 0.75;
            QVERIFY(std::abs(at(shifted, amount) - middle) < 0.01);
        }
    }

    void sampledColorsAverageInLinearLight() {
        // Review of #214: a fine checkerboard of black and white samples as the eye mixes it, the
        // gray of half the light (sRGB 188, L* 76), not the average of the encoded levels (128, L* 54).
        for (const bool deep : {false, true}) {
            QImage board(9, 9, deep ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
            for (int y = 0; y < 9; ++y)
                for (int x = 0; x < 9; ++x)
                    board.setPixelColor(x, y, (x + y) % 2 ? Qt::white : Qt::black);
            // 13 of 25 pixels black about (4, 4).
            const auto lab = masks::sampleColor(board, {4.5, 4.5}, 2);
            QVERIFY(lab.has_value());
            const double light = 12.0 / 25;
            const double expected = 116 * std::cbrt(light) - 16;
            QVERIFY2(std::abs(lab->l - expected) < 0.05, qPrintable(QString("%1 %2").arg(lab->l).arg(expected)));
            QVERIFY(std::abs(lab->a) < 0.05 && std::abs(lab->b) < 0.05);
            const double encoded = masks::labOf(12.0 / 25, 12.0 / 25, 12.0 / 25).l;
            QVERIFY(lab->l > encoded + 20);
        }
    }

    void combinedMasksMixSoftlyInOrder() {
        // Slice 4 (maintainer decision): each part's weight, inverted on its own first, combined in
        // order, add a + b - ab, subtract a(1 - b), intersect ab, then the mask's invert.
        const QSize size(400, 300);
        const auto a = radialMask({0.4, 0.5}, 0.3, 40, 80), b = linearMask({0.2, 0.2}, {0.8, 0.6}, 0),
                   c = radialMask({0.6, 0.4}, 0.2, 0, 50);
        const auto w = [&](const Adjustments::Mask &mask, double x, double y) {
            return masks::weightAt(mask, size, {x, y});
        };
        using M = Adjustments::Mask;
        int partial = 0;
        for (int y = 5; y < size.height(); y += 17)
            for (int x = 3; x < size.width(); x += 13) {
                const double wa = w(a, x, y), wb = w(b, x, y), wc = w(c, x, y);
                partial += wa > 0.05 && wa < 0.95 && wb > 0.05 && wb < 0.95;
                const auto near = [](double got, double want) { return std::abs(got - want) < 1e-9; };
                QVERIFY(near(w(combined(a, {part(M::Add, b)}), x, y), wa + wb - wa * wb));
                QVERIFY(near(w(combined(a, {part(M::Subtract, b)}), x, y), wa * (1 - wb)));
                QVERIFY(near(w(combined(a, {part(M::Intersect, b)}), x, y), wa * wb));
                // In order: a minus b, then with c added, is not c added first.
                const double ab = wa * (1 - wb);
                QVERIFY(near(w(combined(a, {part(M::Subtract, b), part(M::Add, c)}), x, y), ab + wc - ab * wc));
                const double ac = wa + wc - wa * wc;
                QVERIFY(near(w(combined(a, {part(M::Add, c), part(M::Subtract, b)}), x, y), ac * (1 - wb)));
                // A part's invert before combining, the mask's after.
                QVERIFY(near(w(combined(a, {part(M::Intersect, b, true)}), x, y), wa * (1 - wb)));
                auto first = combined(a, {part(M::Intersect, b)});
                first.partInvert = true;
                QVERIFY(near(w(first, x, y), (1 - wa) * wb));
                first.invert = true;
                QVERIFY(near(w(first, x, y), 1 - (1 - wa) * wb));
                // Within 0 to 1.
                const double all = w(combined(a, {part(M::Add, b), part(M::Intersect, c, true), part(M::Subtract, b)}), x, y);
                QVERIFY(all >= 0 && all <= 1);
            }
        // The fixture has pixels where both fade.
        QVERIFY(partial > 5);
        // Rendering weighs each pixel as weightAt does: the overlay is the weight at half opacity.
        auto inverted = combined(a, {part(M::Subtract, b), part(M::Intersect, c, true), part(M::Add, b, true)});
        inverted.invert = true;
        for (const auto &mask : {combined(a, {part(M::Add, c), part(M::Subtract, b)}),
                                 combined(a, {part(M::Subtract, b), part(M::Add, c)}), inverted}) {
            const QImage overlay = masks::overlay(mask, size);
            int worst = 0;
            for (int y = 0; y < size.height(); y += 7)
                for (int x = 0; x < size.width(); x += 7)
                    worst = std::max(worst, std::abs(qAlpha(overlay.pixel(x, y)) -
                                                     int(std::lround(w(mask, x + 0.5, y + 0.5) * 127.5))));
            QVERIFY2(worst <= 1, qPrintable(QString::number(worst)));
        }
        // The subtracted order matters: a minus b is not b minus a.
        QVERIFY(std::abs(w(combined(a, {part(M::Subtract, b)}), 160, 150) - w(combined(b, {part(M::Subtract, a)}), 160, 150)) > 0.1);
        // Range and brush parts combine too, weighing the photo given.
        QImage photo(2, 1, QImage::Format_ARGB32);
        photo.setPixel(0, 0, qRgb(250, 250, 250));
        photo.setPixel(1, 0, qRgb(20, 20, 20));
        const auto bright = luminanceMask(70, 100, 0, 0, 30);
        const auto brush = brushMask({brushStroke({{0.0, 0.5}, {1.0, 0.5}}, 0.9, 0)}, 0);
        const auto only = combined(brush, {part(M::Intersect, bright)});
        QCOMPARE(masks::weightAt(only, photo.size(), {0.5, 0.5}, photo), 1.0);
        QCOMPARE(masks::weightAt(only, photo.size(), {1.5, 0.5}, photo), 0.0);
    }

    void combinedMasksLeaveOutsidePixelsAlone() {
        // Slice 4: pixels outside a combined mask's weight are the photo without it, in the export
        // and in a preview; its reach is the union of added parts, narrowed by an intersected one.
        const QSize full(600, 400);
        const QImage photo = maskFixture(full);
        using M = Adjustments::Mask;
        Adjustments plain;
        plain.values[Adjustments::Contrast] = 20;
        const auto mask = combined(radialMask({0.3, 0.3}, 0.2, 60, 60),
                                   {part(M::Add, radialMask({0.75, 0.7}, 0.1, 0, 30)),
                                    part(M::Subtract, radialMask({0.3, 0.3}, 0.05, 0, 0)),
                                    part(M::Intersect, linearMask({0.5, 0.95}, {0.5, 0.5}, 0), true)});
        Adjustments masked = plain;
        masked.masks = {mask};
        QVERIFY(masked.masks[0].valid());
        for (const QSize size : {full, QSize(150, 100)}) {
            const QImage source = size == full ? photo : photo.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            const QImage without = developPhoto(source, plain), with = developPhoto(source, masked);
            QCOMPARE(maxDifference(without, with, [&](int x, int y) {
                         return masks::weightAt(mask, size, QPointF(x + 0.5, y + 0.5)) <= 0;
                     }),
                     0);
            // Both added areas brighten; the subtracted middle and the part cut by intersect don't.
            const auto lift = [&](double fx, double fy) {
                const QPoint p(int(fx * size.width()), int(fy * size.height()));
                return qGreen(with.pixel(p)) - qGreen(without.pixel(p));
            };
            QVERIFY2(lift(0.3, 0.42) > 15, qPrintable(QString::number(lift(0.3, 0.42))));
            QVERIFY(lift(0.75, 0.7) > 15);
            QCOMPARE(lift(0.3, 0.3), 0);
            QCOMPARE(lift(0.75, 0.97), 0);
            // The reach: within the union, cut above the intersected gradient's start.
            const QRect reach = masks::reach(mask, size);
            QVERIFY(reach.bottom() < size.height() * 0.96 && reach.left() > 0);
        }
    }

    void combinedMaskValidation() {
        // Slice 4: at most Mask::MaxParts parts, each valid, and the brush's limits across them.
        using M = Adjustments::Mask;
        auto mask = radialMask({0.5, 0.5}, 0.2, 20);
        for (int i = 1; i < M::MaxParts; ++i)
            mask.moreParts.push_back(part(i % 2 ? M::Add : M::Intersect, linearMask({0.1, 0.1}, {0.2, 0.2}, 0)));
        QVERIFY(mask.valid());
        QCOMPARE(mask.partCount(), M::MaxParts);
        mask.moreParts.push_back(part(M::Add, linearMask({0.1, 0.1}, {0.2, 0.2}, 0)));
        QVERIFY(!mask.valid());
        mask.moreParts.pop_back();
        mask.moreParts.back().component.end = mask.moreParts.back().component.start;
        QVERIFY(!mask.valid());
        // Two brush parts each within the points' limit, but not together; and two masks so.
        std::vector<QPointF> points;
        for (int i = 0; i < M::MaxBrushPoints / 2 + 1; ++i)
            points.push_back({0.1 + i * 1e-5, 0.5});
        const auto half = brushMask({brushStroke(points, 0.001)}, 10);
        QVERIFY(half.valid());
        const auto both = combined(half, {part(M::Intersect, half)});
        QVERIFY(!both.valid());
        QCOMPARE(both.brushPoints(), 2 * half.brushPoints());
        Adjustments edits;
        edits.masks = {combined(radialMask({0.5, 0.5}, 0.2, 20), {part(M::Add, half)}), half};
        edits.masks[1].id = "2";
        QVERIFY(edits.masks[0].valid() && edits.masks[1].valid());
        QVERIFY(!edits.brushWithinLimits());
        // Two brush parts each within the work limits but not together paint nothing, as one
        // mask beyond them does (a hand-made recipe past the reader's checks).
        std::vector<QPointF> jumps;
        for (int i = 0; i < 1000; ++i)
            jumps.push_back({i % 2 ? 0.1 : 0.16, 20.5 / 40});
        const auto busy = brushMask({brushStroke(jumps, 0.001, 0)}, 10);
        QVERIFY(busy.brushWork().first > M::MaxBrushPieces / 2 && busy.brushWork().first < M::MaxBrushPieces);
        const QSize small(60, 40);
        QVERIFY(qAlpha(masks::overlay(busy, small).pixel(7, 20)) > 0);
        const auto overWork = combined(busy, {part(M::Add, busy)});
        QVERIFY(!overWork.valid());
        QCOMPARE(masks::weightAt(overWork, small, {7.5, 20.5}), 0.0);
        const QImage none = masks::overlay(overWork, small);
        for (int y = 0; y < small.height(); ++y)
            for (int x = 0; x < small.width(); ++x)
                QCOMPARE(qAlpha(none.pixel(x, y)), 0);
        // Comparing: a part's mode, invert, or settings count.
        const auto one = combined(radialMask({0.5, 0.5}, 0.2, 20), {part(M::Add, half)});
        auto other = one;
        QVERIFY(one == other);
        other.moreParts[0].mode = M::Subtract;
        QVERIFY(one != other);
        other = one;
        other.moreParts[0].invert = true;
        QVERIFY(one != other);
        other = one;
        other.partInvert = true;
        QVERIFY(one != other);
        other = one;
        other.moreParts[0].component.strokes[0].flow = 50;
        QVERIFY(one != other);
    }

    void rangeMasksWeighThePhotoNotOtherMasks() {
        // A range mask weighs the photo developed without masks: an earlier mask that brightens the
        // shadows doesn't bring them into a later highlights range.
        const QImage photo = maskFixture(QSize(400, 300));
        Adjustments plain;
        auto shadows = luminanceMask(0, 45, 0, 0, 100);
        auto highlights = luminanceMask(70, 100, 0, 0, 0);
        highlights.id = "2";
        highlights.local[Adjustments::Mask::LocalSaturation] = -100;
        highlights.local[Adjustments::Mask::LocalTemperature] = 80;
        Adjustments both = plain, first = plain;
        both.masks = {shadows, highlights};
        first.masks = {shadows};
        const QImage base = developBasePhoto(photo, plain);
        const auto dark = [&](int x, int y) {
            const QColor c = base.pixelColor(x, y);
            return masks::labOf(c.redF(), c.greenF(), c.blueF()).l < 44;
        };
        const QImage a = developBasePhoto(photo, both), b = developBasePhoto(photo, first);
        QVERIFY(maxDifference(b, base, dark) > 30);
        QCOMPARE(maxDifference(a, b, dark), 0);
    }

    static Adjustments::Mask::Stroke brushStroke(std::vector<QPointF> points, double size, int feather = 50,
                                                 int flow = 100, bool erase = false) {
        Adjustments::Mask::Stroke stroke;
        stroke.points = std::move(points);
        stroke.size = size;
        stroke.feather = feather;
        stroke.flow = flow;
        stroke.erase = erase;
        return stroke;
    }

    static Adjustments::Mask brushMask(std::vector<Adjustments::Mask::Stroke> strokes, int exposure) {
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Brush 1";
        mask.kind = Adjustments::Mask::Brush;
        mask.strokes = std::move(strokes);
        mask.local[Adjustments::Mask::LocalExposure] = exposure;
        return mask;
    }

    void brushLeavesOutsidePixelsAlone() {
        // Slice 2: a brush stroke changes the pixels it covers, and every pixel it doesn't cover is
        // exactly the photo without it, in a preview and in a large export (which develops only the
        // strokes' reach).
        for (const QSize size : {QSize(600, 400), QSize(2600, 1700)}) {
            const QImage photo = maskFixture(size);
            Adjustments plain;
            plain.values[Adjustments::Contrast] = 20;
            Adjustments masked = plain;
            masked.masks = {brushMask({brushStroke({{0.2, 0.3}, {0.3, 0.35}, {0.45, 0.3}}, 0.04, 40)}, 60)};
            masked.masks[0].local[Adjustments::Mask::LocalSaturation] = 40;
            const QImage without = developPhoto(photo, plain), with = developPhoto(photo, masked);
            const QRect reach = masks::reach(masked.masks[0], size);
            QVERIFY(!reach.isEmpty() && reach.width() < size.width() / 2);
            const auto &mask = masked.masks[0];
            QCOMPARE(maxDifference(without, with, [&](int x, int y) {
                         return !reach.contains(x, y) || masks::weightAt(mask, size, QPointF(x + 0.5, y + 0.5)) <= 0;
                     }),
                     0);
            // On the path, at full weight, it is brighter.
            const QPoint on(int(0.3 * size.width()), int(0.35 * size.height()));
            QCOMPARE(masks::weightAt(mask, size, QPointF(on) + QPointF(0.5, 0.5)), 1.0);
            QVERIFY(qGreen(with.pixel(on)) > qGreen(without.pixel(on)) + 20);
            // Every pixel the brush weighs is within its reach.
            for (int y = 0; y < size.height(); y += size.height() > 1000 ? 7 : 1)
                for (int x = 0; x < size.width(); x += size.width() > 1000 ? 7 : 1)
                    if (!reach.contains(x, y))
                        QVERIFY2(masks::weightAt(mask, size, QPointF(x + 0.5, y + 0.5)) <= 0,
                                 qPrintable(QString("%1,%2").arg(x).arg(y)));
        }
    }

    void brushFlowBuildsUpAndEraseSubtracts() {
        const QSize size(400, 300);
        const QPointF at(200.5, 150.5);
        const auto weight = [&](std::vector<Adjustments::Mask::Stroke> strokes, bool invert = false) {
            auto mask = brushMask(std::move(strokes), 50);
            mask.invert = invert;
            return masks::weightAt(mask, size, at);
        };
        const auto dot = [](int flow, bool erase = false) {
            return brushStroke({{0.5, 0.5}}, 0.1, 0, flow, erase);
        };
        QCOMPARE(weight({dot(100)}), 1.0);
        QVERIFY(std::abs(weight({dot(50)}) - 0.5) < 1e-6);
        // Strokes build up on each other...
        QVERIFY(std::abs(weight({dot(50), dot(50)}) - 0.75) < 1e-6);
        QVERIFY(std::abs(weight({dot(50), dot(50), dot(50)}) - 0.875) < 1e-6);
        // ...but a stroke going over itself doesn't.
        QVERIFY(std::abs(weight({brushStroke({{0.4, 0.5}, {0.6, 0.5}, {0.4, 0.5}, {0.6, 0.5}}, 0.1, 0, 50)}) - 0.5) < 1e-6);
        // Erase takes it away by its flow, and erasing nothing leaves nothing.
        QCOMPARE(weight({dot(100), dot(100, true)}), 0.0);
        QVERIFY(std::abs(weight({dot(100), dot(50, true)}) - 0.5) < 1e-6);
        QVERIFY(std::abs(weight({dot(50), dot(50, true)}) - 0.25) < 1e-6);
        QCOMPARE(weight({dot(100, true)}), 0.0);
        QCOMPARE(weight({dot(100, true), dot(50)}), 0.5);
        // Inverted, the weight is the rest.
        QVERIFY(std::abs(weight({dot(50), dot(50)}, true) - 0.25) < 1e-6);
        // The feather fades from the path to the radius smoothly; feather 0 is a hard edge.
        const double radius = 0.1 * 0.5 * std::hypot(400.0, 300.0);  // 25 px
        const auto across = [&](int feather, double dx) {
            return masks::weightAt(brushMask({brushStroke({{0.5, 0.5}}, 0.1, feather)}, 50), size,
                                   QPointF(200 + dx, 150));
        };
        QCOMPARE(across(0, radius - 1), 1.0);
        QCOMPARE(across(0, radius + 1), 0.0);
        double previous = 1.0;
        for (int dx = 0; dx <= 26; ++dx) {
            const double w = across(100, dx);
            QVERIFY2(w <= previous + 1e-9, qPrintable(QString("%1: %2 after %3").arg(dx).arg(w).arg(previous)));
            previous = w;
        }
        QCOMPARE(across(100, 26), 0.0);
        QVERIFY(across(100, 12) > 0.4 && across(100, 12) < 0.6);
        // The develop path weighs as weightAt says: the overlay's alpha follows it.
        const auto mask = brushMask({brushStroke({{0.3, 0.3}, {0.7, 0.6}}, 0.08, 60, 70), dot(40, true)}, 50);
        const QImage overlay = masks::overlay(mask, size);
        for (int y = 0; y < size.height(); y += 3)
            for (int x = 0; x < size.width(); x += 3)
                QCOMPARE(qAlpha(overlay.pixel(x, y)),
                         int(std::lround(masks::weightAt(mask, size, QPointF(x + 0.5, y + 0.5)) * 127.5)));
    }

    void brushMapsCachedAsTheyArePainted() {
        // The preview keeps each brush mask's painted weight, and paints only the newest stroke when
        // one is added or grows: the result is exactly what painting them all again gives.
        const QImage photo = maskFixture(QSize(400, 300));
        Adjustments edits;
        auto mask = brushMask({brushStroke({{0.2, 0.2}, {0.5, 0.4}}, 0.06, 50, 60)}, 50);
        edits.masks = {mask};
        const masks::CacheLayers caching;
        const auto restore = qScopeGuard([] { masks::clearCache(); });
        masks::clearCache();
        developBasePhoto(photo, edits);
        QCOMPARE(masks::cachedBrushMapCount(), 1);
        // A second stroke, growing as it is painted.
        std::vector<QPointF> path{{0.6, 0.6}};
        for (int i = 0; i < 6; ++i) {
            path.push_back({0.6 - 0.05 * i, 0.6 - 0.04 * i});
            edits.masks[0].strokes = {mask.strokes[0], brushStroke(path, 0.05, 30, 80, i % 2)};
            const QImage cached = developBasePhoto(photo, edits);
            masks::clearCache();
            const QImage fresh = developBasePhoto(photo, edits);
            QCOMPARE(maxDifference(cached, fresh, [](int, int) { return true; }), 0);
        }
        // Another mask's settings, or its local adjustments, don't paint it again.
        const int maps = masks::cachedBrushMapCount();
        edits.masks[0].local[Adjustments::Mask::LocalSaturation] = 30;
        edits.masks[0].invert = true;
        developBasePhoto(photo, edits);
        QCOMPARE(masks::cachedBrushMapCount(), maps);
    }

    void brushLongStrokeReusesEarlierStrokes() {
        // Review of #213: while a stroke grows over many updates, every update starts from the map of
        // the strokes before it, which stays cached however long the stroke, even as other photos'
        // maps fill the cache; painting from nothing happens once.
        const QImage photo = maskFixture(QSize(1280, 853));
        Adjustments edits;
        std::vector<Adjustments::Mask::Stroke> earlier;
        for (int i = 0; i < 5; ++i)
            earlier.push_back(brushStroke({{0.1, 0.1 + 0.15 * i}, {0.9, 0.15 + 0.15 * i}}, 0.1, 50, 70));
        edits.masks = {brushMask(earlier, 40)};
        const masks::CacheLayers caching;
        const auto restore = qScopeGuard([] { masks::clearCache(); });
        masks::clearCache();
        developBasePhoto(photo, edits);
        QCOMPARE(masks::fullBrushPaints(), 1);
        const QImage other = maskFixture(QSize(2000, 1500));
        std::vector<QPointF> path{{0.5, 0.5}};
        for (int update = 0; update < 40; ++update) {
            path.push_back({0.5 + 0.01 * std::sin(update), 0.5 + 0.01 * update});
            edits.masks[0].strokes = earlier;
            edits.masks[0].strokes.push_back(brushStroke(path, 0.1, 50, 70));
            developBasePhoto(photo, edits);
            // Only the strokes before, and before the last of them (kept when they were first
            // painted), and the growing stroke as it is now: none of it as it was.
            if (update == 3)
                QCOMPARE(masks::cachedBrushMapCount(), 3);
            // Now and then another photo's brush, 12 MB of map each, as when moving between photos.
            if (update % 5 == 4) {
                Adjustments brushed;
                brushed.masks = {brushMask({brushStroke({{0.3, 0.3 + 0.05 * (update / 5)}}, 0.2)}, 20)};
                developBasePhoto(other, brushed);
            }
        }
        QCOMPARE(masks::fullBrushPaints(), 1 + 8);
        // Only a stroke's own earlier map gives way: two masks of a stroke each keep theirs.
        masks::clearCache();
        Adjustments two;
        two.masks = {brushMask({brushStroke({{0.2, 0.2}}, 0.1)}, 20), brushMask({brushStroke({{0.7, 0.7}}, 0.1)}, -20)};
        two.masks[1].id = "2";
        developBasePhoto(photo, two);
        developBasePhoto(photo, two);
        QCOMPARE(masks::fullBrushPaints(), 2);
    }

    void brushMapsCachedBySize() {
        // The same strokes at another size are painted for it, not taken from the first size's map.
        Adjustments edits;
        edits.masks = {brushMask({brushStroke({{0.2, 0.2}, {0.7, 0.6}}, 0.08, 40, 80)}, 50)};
        const auto restore = qScopeGuard([] { masks::clearCache(); });
        masks::clearCache();
        for (const QSize size : {QSize(400, 300), QSize(200, 150), QSize(400, 300)}) {
            const QImage photo = maskFixture(size);
            QImage cached;
            {
                const masks::CacheLayers caching;
                cached = developBasePhoto(photo, edits);
            }
            // Painted alone, outside the preview's cache.
            const QImage fresh = developBasePhoto(photo, edits);
            QCOMPARE(cached.size(), size);
            QCOMPARE(maxDifference(cached, fresh, [](int, int) { return true; }), 0);
        }
        QCOMPARE(masks::cachedBrushMapCount(), 2);
    }

    void brushOverTheWorkLimitPaintsNothing() {
        // Review of #213: a hand-made recipe of 20,000 points jumping corner to corner under the
        // smallest brush is no mask (the catalog refuses it), and if one reaches the renderer anyway
        // it paints nothing at once, rather than taking seconds and gigabytes.
        std::vector<QPointF> jumps;
        for (int i = 0; i < Adjustments::Mask::MaxBrushPoints; ++i)
            jumps.push_back(i % 2 ? QPointF(1, 1) : QPointF(0, 0));
        Adjustments edits;
        edits.masks = {brushMask({brushStroke(jumps, Adjustments::Mask::MinBrushSize)}, 40)};
        QVERIFY(!edits.masks[0].valid());
        QVERIFY(!edits.brushWithinLimits());
        const QImage photo = maskFixture(QSize(1280, 853));
        QElapsedTimer timer;
        timer.start();
        QImage developed;
        {
            const masks::CacheLayers caching;
            developed = developBasePhoto(photo, edits);
        }
        masks::clearCache();
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(maxDifference(developed, developBasePhoto(photo, {}), [](int, int) { return true; }), 0);
        QCOMPARE(masks::weightAt(edits.masks[0], photo.size(), {1.5, 1.5}), 0.0);
        QVERIFY(masks::reach(edits.masks[0], photo.size()).isEmpty());
        // Painting's worst within the limits: points half a radius apart, and the largest brush at
        // the coverage limit.
        auto painted = brushStroke({}, 0.0025);
        for (int i = 0; i < Adjustments::Mask::MaxBrushPoints; ++i)
            painted.points.push_back({0.1 + 0.8 * std::abs(std::fmod(i * 0.00125 / 0.8, 2.0) - 1), 0.5});
        QVERIFY(brushMask({painted}, 10).valid());
        QVERIFY(brushMask({brushStroke(std::vector<QPointF>(4800, QPointF(0.5, 0.5)), 0.25)}, 10).valid());
        QVERIFY(!brushMask({brushStroke(std::vector<QPointF>(4900, QPointF(0.5, 0.5)), 0.25)}, 10).valid());
    }

    void brushExportsWithoutTheCacheAgree() {
        // Outside the preview nothing is cached, and the strokes' reach gives what the whole image does.
        const QImage photo = maskFixture(QSize(400, 300));
        Adjustments edits;
        edits.masks = {brushMask({brushStroke({{0.2, 0.2}, {0.5, 0.4}}, 0.06, 50, 60),
                                  brushStroke({{0.4, 0.3}}, 0.05, 20, 100, true)}, 50)};
        masks::clearCache();
        const QImage uncached = developBasePhoto(photo, edits);
        QCOMPARE(masks::cachedBrushMapCount(), 0);
        QImage cached;
        {
            const masks::CacheLayers caching;
            cached = developBasePhoto(photo, edits);
        }
        QVERIFY(masks::cachedBrushMapCount() > 0);
        masks::clearCache();
        QCOMPARE(maxDifference(cached, uncached, [](int, int) { return true; }), 0);
    }

    void brushStrokeValidation() {
        const auto good = brushStroke({{0.5, 0.5}}, 0.05);
        QVERIFY(good.valid());
        for (const auto &broken : std::vector<std::function<void(Adjustments::Mask::Stroke &)>>{
                 [](auto &s) { s.points.clear(); }, [](auto &s) { s.points = {{2.5, 0.5}}; },
                 [](auto &s) { s.points = {{0.5, -1.5}}; }, [](auto &s) { s.points = {{std::nan(""), 0.5}}; },
                 [](auto &s) { s.size = 0; }, [](auto &s) { s.size = 1.5; }, [](auto &s) { s.size = std::nan(""); },
                 [](auto &s) { s.feather = -1; }, [](auto &s) { s.feather = 101; }, [](auto &s) { s.flow = 0; },
                 [](auto &s) { s.flow = 101; }}) {
            auto stroke = good;
            broken(stroke);
            QVERIFY(!stroke.valid());
            QVERIFY(!brushMask({stroke}, 10).valid());
        }
        // A brush with no strokes yet is a mask, and the points cap holds across a mask's strokes.
        QVERIFY(brushMask({}, 10).valid());
        auto many = brushStroke(std::vector<QPointF>(Adjustments::Mask::MaxBrushPoints / 2, QPointF(0.5, 0.5)), 0.05);
        QVERIFY(brushMask({many, many}, 10).valid());
        many.points.push_back({0.5, 0.5});
        QVERIFY(!brushMask({many, many}, 10).valid());
        // Equality looks at the strokes.
        QVERIFY(!(brushMask({good}, 10) == brushMask({}, 10)));
        QVERIFY(brushMask({good}, 10) == brushMask({good}, 10));
    }

    void maskRenderTimes() {
        // Performance (issue #22): a preview's develop with 0, 1, and 3 masks, and a 24 MP export.
        // Reported, not judged, beyond a generous bound, since machines differ.
        const auto timed = [](const QImage &photo, const Adjustments &edits, int repeats) {
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < repeats; ++i)
                developBasePhoto(photo, edits);
            return double(timer.nsecsElapsed()) / 1e6 / repeats;
        };
        const auto withMasks = [](int count) {
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 15;
            for (int i = 0; i < count; ++i) {
                auto mask = i % 2 ? radialMask({0.3 + 0.2 * i, 0.5}, 0.3, 40) : linearMask({0.5, 0.0}, {0.5, 0.6}, -40);
                mask.id = QString::number(i + 1);
                mask.local[Adjustments::Mask::LocalSaturation] = 10 * (i + 1);
                edits.masks.push_back(mask);
            }
            return edits;
        };
        const QImage preview = maskFixture(QSize(1280, 853));
        QStringList report;
        const masks::CacheLayers caching;  // as the editor's preview does
        for (const int count : {0, 1, 3}) {
            masks::clearCache();
            const double first = timed(preview, withMasks(count), 1);
            // Moving a mask reuses the cached layers.
            auto moved = withMasks(count);
            for (auto &mask : moved.masks)
                mask.center += QPointF(0.01, 0), mask.end += QPointF(0, 0.01);
            const double cached = timed(preview, moved, 3);
            report << QString("preview 1280x853, %1 masks: %2 ms first, %3 ms moved").arg(count).arg(first, 0, 'f', 1).arg(cached, 0, 'f', 1);
        }
        const QImage large = maskFixture(QSize(6000, 4000));
        for (const int count : {0, 1, 3}) {
            const double ms = timed(large, withMasks(count), 1);
            report << QString("export 6000x4000, %1 masks: %2 ms").arg(count).arg(ms, 0, 'f', 0);
            QVERIFY(ms < 60000);
        }
        // Brushes (slice 2): strokes spaced as painting keeps them (half the radius), back and forth
        // over the photo, 2,000 points and the cap of 20,000, at a small and a large brush.
        const auto scribble = [](int points, double size, QSize photoSize) {
            const double half = 0.5 * std::hypot(double(photoSize.width()), double(photoSize.height()));
            const double step = size * half / 2;
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 15;
            Adjustments::Mask mask = brushMask({}, 40);
            Adjustments::Mask::Stroke stroke = brushStroke({}, size, 50, 70);
            double x = 0.05 * photoSize.width(), y = 0.1 * photoSize.height(), direction = 1;
            for (int i = 0; i < points; ++i) {
                stroke.points.push_back({x / photoSize.width(), y / photoSize.height()});
                x += direction * step;
                if (x > 0.95 * photoSize.width() || x < 0.05 * photoSize.width()) {
                    direction = -direction;
                    y += 3 * step;
                    if (y > 0.9 * photoSize.height())
                        y = 0.1 * photoSize.height();
                }
                // A stroke every 500 points.
                if (stroke.points.size() == 500) {
                    mask.strokes.push_back(stroke);
                    stroke.points.clear();
                }
            }
            if (!stroke.points.empty())
                mask.strokes.push_back(stroke);
            edits.masks = {mask};
            return edits;
        };
        for (const int points : {2000, Adjustments::Mask::MaxBrushPoints})
            for (const double size : {0.02, 0.1}) {
                masks::clearCache();
                auto edits = scribble(points, size, preview.size());
                const double first = timed(preview, edits, 1);
                // Painting: the last stroke grows by a point.
                auto &last = edits.masks[0].strokes.back().points;
                last.back() += QPointF(0.001, 0.001);
                const double grown = timed(preview, edits, 1);
                const double ms = timed(large, scribble(points, size, large.size()), 1);
                report << QString("brush %1 points, size %2: preview %3 ms first, %4 ms as a stroke grows; export 6000x4000 %5 ms")
                              .arg(points).arg(size).arg(first, 0, 'f', 1).arg(grown, 0, 'f', 1).arg(ms, 0, 'f', 0);
                QVERIFY(ms < 120000);
            }
        // Range masks (slice 3): 1 to 3, alternating luminance and color, each weighing every pixel
        // by its color; a slider moved reuses the cached layers.
        const auto withRanges = [](int count) {
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 15;
            for (int i = 0; i < count; ++i) {
                auto mask = i % 2 ? colorMask({masks::labOf(0.4, 0.4, 0.45), masks::labOf(0.9, 0.9, 0.9)}, 40, 30)
                                  : luminanceMask(20 + 20 * i, 70 + 10 * i, 15, 15, -30);
                mask.id = QString::number(i + 1);
                mask.local[Adjustments::Mask::LocalSaturation] = 10 * (i + 1);
                edits.masks.push_back(mask);
            }
            return edits;
        };
        for (const int count : {1, 2, 3}) {
            masks::clearCache();
            const double first = timed(preview, withRanges(count), 1);
            auto moved = withRanges(count);
            for (auto &mask : moved.masks)
                mask.low += 1, mask.amount += 1;
            const double cached = timed(preview, moved, 3);
            const double ms = timed(large, withRanges(count), 1);
            report << QString("range %1 masks: preview %2 ms first, %3 ms a slider moved; export 6000x4000 %4 ms")
                          .arg(count).arg(first, 0, 'f', 1).arg(cached, 0, 'f', 1).arg(ms, 0, 'f', 0);
            QVERIFY(ms < 60000);
        }
        // Combined (slice 4): one mask of 3 parts, a radial with a luminance range intersected and
        // a brush subtracted, and the same with a gradient added instead.
        const auto threeParts = [&](QSize photoSize, bool range) {
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 15;
            auto strokes = scribble(2000, 0.05, photoSize).masks[0];
            auto mask = combined(radialMask({0.4, 0.5}, 0.4, 40, 60),
                                 {range ? part(Adjustments::Mask::Intersect, luminanceMask(40, 80, 15, 15, 0))
                                        : part(Adjustments::Mask::Add, linearMask({0.5, 0.0}, {0.5, 0.4}, 0)),
                                  part(Adjustments::Mask::Subtract, strokes)});
            mask.local[Adjustments::Mask::LocalSaturation] = 20;
            edits.masks = {mask};
            return edits;
        };
        for (const bool range : {false, true}) {
            masks::clearCache();
            const double first = timed(preview, threeParts(preview.size(), range), 1);
            auto moved = threeParts(preview.size(), range);
            moved.masks[0].center += QPointF(0.01, 0);
            const double cached = timed(preview, moved, 3);
            const double ms = timed(large, threeParts(large.size(), range), 1);
            report << QString("3 parts (%1): preview %2 ms first, %3 ms a handle moved; export 6000x4000 %4 ms")
                          .arg(range ? "radial, luminance, brush" : "radial, linear, brush")
                          .arg(first, 0, 'f', 1).arg(cached, 0, 'f', 1).arg(ms, 0, 'f', 0);
            QVERIFY(ms < 60000);
        }
        masks::clearCache();
        qInfo().noquote() << report.join("\n");
    }

    // Retouching (issue #24). A textured gray ramp, darker to the left, with grain, so a heal has
    // texture to copy and a brightness to match; dust, darker disks, where asked.
    static int grain(int x, int y) {
        quint32 h = quint32(x) * 73856093u ^ quint32(y) * 19349663u;
        h ^= h >> 13;
        h *= 0x5bd1e995u;
        h ^= h >> 15;
        return int(h % 25) - 12;
    }
    static QImage retouchFixture(QSize size, const std::vector<std::pair<QPointF, double>> &dust = {}) {
        QImage image(size, QImage::Format_ARGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                int tone = 60 + 120 * x / size.width() + grain(x, y);
                for (const auto &[center, radius] : dust)
                    if (std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) < radius)
                        tone -= 70;
                tone = std::clamp(tone, 0, 255);
                image.setPixel(x, y, qRgb(tone, tone, std::min(255, tone + 4)));
            }
        return image;
    }
    static Adjustments::Spot spot(Adjustments::Spot::Type type, QPointF target, QPointF source, double size,
                                  int feather = 50, int opacity = 100) {
        Adjustments::Spot s;
        s.type = type;
        s.target = target;
        s.source = source;
        s.size = size;
        s.feather = feather;
        s.opacity = opacity;
        return s;
    }

    void healRemovesDust() {
        // Acceptance (issue #24): a heal spot over a dust speck takes it out, matching the brightness
        // around it though its source is darker, and keeping the grain; every pixel outside its circle
        // stays exactly as it was. A clone from the same source leaves the source's brightness.
        const QSize size(600, 400);
        const QPointF center(300, 200);
        const QImage clean = retouchFixture(size);
        const QImage dusty = retouchFixture(size, {{center, 6}});
        const double half = 0.5 * std::hypot(600.0, 400.0);
        const double radius = 10;
        // 40 pixels to the left: 8 levels darker on the ramp.
        const auto healed = [&](Adjustments::Spot::Type type, bool deep) {
            QImage image = deep ? dusty.convertToFormat(QImage::Format_RGBA64) : dusty;
            retouch::apply(image, {spot(type, {0.5, 0.5}, {260.0 / 600, 0.5}, radius / half, 30)});
            return image.convertToFormat(QImage::Format_ARGB32);
        };
        for (const bool deep : {false, true}) {
            const QImage heal = healed(Adjustments::Spot::Heal, deep), clone = healed(Adjustments::Spot::Clone, deep);
            const auto stats = [&](const QImage &image) {
                // Over the dust: the mean difference from the clean photo, the mean absolute one, and
                // the grain's spread, and the clean photo's.
                double bias = 0, error = 0, n = 0, sum = 0, squares = 0, cleanSum = 0, cleanSquares = 0;
                for (int y = 190; y < 210; ++y)
                    for (int x = 290; x < 310; ++x)
                        if (std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) < 6) {
                            const int got = qRed(image.pixel(x, y)), want = qRed(clean.pixel(x, y));
                            bias += got - want, error += std::abs(got - want), ++n;
                            sum += got, squares += got * got, cleanSum += want, cleanSquares += want * want;
                        }
                const double spread = std::sqrt(squares / n - (sum / n) * (sum / n));
                const double cleanSpread = std::sqrt(cleanSquares / n - (cleanSum / n) * (cleanSum / n));
                return std::tuple{bias / n, error / n, spread / cleanSpread};
            };
            const auto [healBias, healError, healGrain] = stats(heal);
            const auto [cloneBias, cloneError, cloneGrain] = stats(clone);
            const auto [dustBias, dustError, dustGrain] = stats(dusty);
            Q_UNUSED(dustError);
            Q_UNUSED(dustGrain);
            Q_UNUSED(cloneError);
            const QString report = QString("deep %1: dust %2, heal %3 (|%4|, grain %5), clone %6 (grain %7)")
                                       .arg(deep).arg(dustBias).arg(healBias).arg(healError).arg(healGrain)
                                       .arg(cloneBias).arg(cloneGrain);
            QVERIFY2(dustBias < -60, qPrintable(report));
            QVERIFY2(std::abs(healBias) < 2, qPrintable(report));
            // Grain against grain: about the spread of the difference of two grains.
            QVERIFY2(healError < 12, qPrintable(report));
            QVERIFY2(healGrain > 0.6 && healGrain < 1.6, qPrintable(report));
            QVERIFY2(cloneBias < -5, qPrintable(report));
            QVERIFY2(cloneGrain > 0.6, qPrintable(report));
            for (const QImage &image : {heal, clone})
                QCOMPARE(maxDifference(image, dusty, [&](int x, int y) {
                             return std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) >= radius;
                         }),
                         0);
        }
    }

    void healFollowsTheGradientAround() {
        // A heal spot on a slope, its source on flat ground: the correction keeps the slope across the
        // spot in its direction, vertical or diagonal, not only the brightness on average. The mean
        // error over each quarter of the spot stays small (the whole spot's mean can't tell a slope
        // from its mirror image).
        const QSize size(600, 400);
        const QPointF center(450, 200);
        const double half = 0.5 * std::hypot(600.0, 400.0), radius = 12;
        for (const QPointF direction : {QPointF(0, 1), QPointF(M_SQRT1_2, M_SQRT1_2), QPointF(M_SQRT1_2, -M_SQRT1_2)}) {
            const auto photo = [&](bool dust) {
                QImage image(size, QImage::Format_ARGB32);
                for (int y = 0; y < size.height(); ++y)
                    for (int x = 0; x < size.width(); ++x) {
                        double tone = 128 + grain(x, y) / 2.0;
                        if (x >= 300)
                            tone += 3 * ((x + 0.5 - center.x()) * direction.x() + (y + 0.5 - center.y()) * direction.y());
                        if (dust && std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) < 6)
                            tone -= 70;
                        const int v = std::clamp(int(std::lround(tone)), 0, 255);
                        image.setPixel(x, y, qRgb(v, v, v));
                    }
                return image;
            };
            const QImage clean = photo(false);
            for (const bool deep : {false, true}) {
                QImage image = photo(true);
                if (deep)
                    image = image.convertToFormat(QImage::Format_RGBA64);
                retouch::apply(image, {spot(Adjustments::Spot::Heal, {450.0 / 600, 0.5}, {150.0 / 600, 0.5},
                                            radius / half, 0)});
                image = image.convertToFormat(QImage::Format_ARGB32);
                double bias[4] = {0, 0, 0, 0}, count[4] = {0, 0, 0, 0};
                for (int y = 185; y < 215; ++y)
                    for (int x = 435; x < 465; ++x) {
                        const double dx = x + 0.5 - center.x(), dy = y + 0.5 - center.y();
                        if (std::hypot(dx, dy) >= radius - 1)
                            continue;
                        const int quarter = (dx >= 0 ? 1 : 0) + (dy >= 0 ? 2 : 0);
                        bias[quarter] += qRed(image.pixel(x, y)) - qRed(clean.pixel(x, y));
                        ++count[quarter];
                    }
                QString report = QString("direction %1,%2 deep %3:").arg(direction.x()).arg(direction.y()).arg(deep);
                double worst = 0;
                for (int q = 0; q < 4; ++q) {
                    report += QString(" %1").arg(bias[q] / count[q]);
                    worst = std::max(worst, std::abs(bias[q] / count[q]));
                }
                QVERIFY2(worst < 2.5, qPrintable(report));
            }
        }
    }

    void spotWeightAndOpacity() {
        // Feather 0 is a hard edge; 100 fades from the center; opacity scales the change.
        const Adjustments::Spot hard = spot(Adjustments::Spot::Clone, {0.5, 0.5}, {0.2, 0.5}, 0.05, 0);
        QCOMPARE(retouch::weight(hard, 10, 9.99), 1.0);
        QCOMPARE(retouch::weight(hard, 10, 10), 0.0);
        const Adjustments::Spot soft = spot(Adjustments::Spot::Clone, {0.5, 0.5}, {0.2, 0.5}, 0.05, 100);
        QCOMPARE(retouch::weight(soft, 10, 0), 1.0);
        QVERIFY(qAbs(retouch::weight(soft, 10, 5) - 0.5) < 1e-9);
        const Adjustments::Spot half = spot(Adjustments::Spot::Clone, {0.5, 0.5}, {0.2, 0.5}, 0.05, 50);
        QCOMPARE(retouch::weight(half, 10, 5), 1.0);
        QVERIFY(retouch::weight(half, 10, 7.5) > 0.4 && retouch::weight(half, 10, 7.5) < 0.6);
        // Opacity: a flat image, cloned from a brighter flat half.
        QImage image(200, 100, QImage::Format_ARGB32);
        image.fill(qRgb(40, 40, 40));
        for (int y = 0; y < 100; ++y)
            for (int x = 100; x < 200; ++x)
                image.setPixel(x, y, qRgb(240, 240, 240));
        const double halfDiagonal = 0.5 * std::hypot(200.0, 100.0);
        for (const int opacity : {0, 50, 100}) {
            QImage out = image;
            retouch::apply(out, {spot(Adjustments::Spot::Clone, {0.25, 0.5}, {0.75, 0.5}, 10 / halfDiagonal, 0, opacity)});
            QCOMPARE(qRed(out.pixel(50, 50)), 40 + 200 * opacity / 100);
        }
    }

    void spotsApplyInOrder() {
        // Each spot works on what the ones before it left: a second spot cloning from the first's
        // target copies the first's result. In the other order it copies the photo as it was.
        QImage image(300, 100, QImage::Format_ARGB32);
        image.fill(qRgb(100, 100, 100));
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 50; ++x)
                image.setPixel(x, y, qRgb(220, 30, 30));
        const double half = 0.5 * std::hypot(300.0, 100.0);
        const double size = 8 / half;
        const auto first = spot(Adjustments::Spot::Clone, {125 / 300.0, 0.5}, {25 / 300.0, 0.5}, size, 0);
        const auto second = spot(Adjustments::Spot::Clone, {225 / 300.0, 0.5}, {125 / 300.0, 0.5}, size, 0);
        QImage inOrder = image;
        retouch::apply(inOrder, {first, second});
        QCOMPARE(inOrder.pixel(125, 50), qRgb(220, 30, 30));
        QCOMPARE(inOrder.pixel(225, 50), qRgb(220, 30, 30));
        QImage reversed = image;
        retouch::apply(reversed, {second, first});
        QCOMPARE(reversed.pixel(125, 50), qRgb(220, 30, 30));
        QCOMPARE(reversed.pixel(225, 50), qRgb(100, 100, 100));
        // A spot overlapping its own source reads the source as it was before the spot.
        QImage overlapping = image;
        retouch::apply(overlapping, {spot(Adjustments::Spot::Clone, {60 / 300.0, 0.5}, {50 / 300.0, 0.5}, size, 0)});
        for (int x = 53; x < 68; ++x)
            QCOMPARE(overlapping.pixel(x, 50), image.pixel(x - 10, 50));
    }

    void spotSourceKeptInsidePhoto() {
        // A source at the photo's corner is taken from where its whole circle lies inside the photo;
        // a target at the edge changes only the photo's own pixels.
        const QSize size(400, 300);
        const QImage photo = retouchFixture(size);
        const double half = 0.5 * std::hypot(400.0, 300.0);
        const auto corner = spot(Adjustments::Spot::Clone, {0.5, 0.5}, {0, 0}, 20 / half, 0);
        const auto place = retouch::placement(corner, size);
        QVERIFY(qAbs(place.source.x() - 20) < 1e-9 && qAbs(place.source.y() - 20) < 1e-9);
        QImage out = photo;
        retouch::apply(out, {corner});
        // The target's center (200, 150) now holds the pixel 180 to the left and 130 up.
        QCOMPARE(out.pixel(200, 150), photo.pixel(20, 20));
        QCOMPARE(out.pixel(210, 160), photo.pixel(30, 30));
        // At the edge, and the largest spot on a small photo: no pixel off the photo is touched.
        QImage edge = photo;
        retouch::apply(edge, {spot(Adjustments::Spot::Heal, {1, 0}, {1, 1}, Adjustments::Spot::MaxSize)});
        QImage tiny(QSize(7, 5), QImage::Format_ARGB32);
        tiny.fill(qRgb(10, 20, 30));
        retouch::apply(tiny, {spot(Adjustments::Spot::Heal, {0.5, 0.5}, {0, 1}, Adjustments::Spot::MaxSize)});
        QCOMPARE(tiny.pixel(3, 2), qRgb(10, 20, 30));
    }

    void findSourceMatchesSurroundings() {
        // A bright band across a grainy darker photo: a spot inside the band finds its source in the
        // band, not in the dark above or below, at least its width away and near; the same each time.
        QImage image(600, 400, QImage::Format_ARGB32);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 600; ++x) {
                const int tone = (y >= 180 && y < 222 ? 180 : 70) + grain(x, y);
                image.setPixel(x, y, qRgb(tone, tone, tone));
            }
        const QPointF target(300, 200);
        const double radius = 8;
        const QPointF found = retouch::findSource(image, target, radius);
        const QString where = QString("%1, %2").arg(found.x()).arg(found.y());
        QVERIFY2(found.y() - radius - 2 >= 180 && found.y() + radius + 2 <= 222, qPrintable(where));
        const double distance = std::hypot(found.x() - target.x(), found.y() - target.y());
        QVERIFY2(distance >= 2 * radius && distance < 12 * radius, qPrintable(where));
        QCOMPARE(retouch::findSource(image, target, radius), found);
        QCOMPARE(retouch::findSource(image.convertToFormat(QImage::Format_RGBA64), target, radius), found);
        // At a corner, inside the photo.
        const QPointF cornered = retouch::findSource(image, QPointF(3, 3), radius);
        QVERIFY(cornered.x() >= radius && cornered.y() >= radius);
    }

    void retouchPreviewMatchesExport() {
        // Acceptance (issue #24): spots develop the same in a preview and in an export above
        // maxCachedPixels, where masks develop only their reach, here with sources far from their
        // targets; a range mask weighs the healed photo, and the spots go before the tone.
        const QSize size(3000, 2000);
        QVERIFY(qint64(size.width()) * size.height() > masks::maxCachedPixels);
        const QSize small(600, 400);
        const auto dust = std::vector<std::pair<QPointF, double>>{{{600, 600}, 20}, {{2400, 1500}, 25}, {{1500, 300}, 15}};
        const QImage photo = retouchFixture(size, dust);
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 40;
        edits.values[Adjustments::Contrast] = 20;
        edits.spots = {spot(Adjustments::Spot::Heal, {0.2, 0.3}, {0.8, 0.7}, 0.02),
                       spot(Adjustments::Spot::Clone, {0.8, 0.75}, {0.1, 0.9}, 0.025, 40),
                       spot(Adjustments::Spot::Heal, {0.5, 0.15}, {0.45, 0.6}, 0.015, 60, 80)};
        auto mask = luminanceMask(0, 40, 0, 10, 60);
        edits.masks = {mask, radialMask({0.25, 0.3}, 0.1, -40)};
        edits.masks[1].id = "2";
        const QImage exported = developPhoto(photo, edits).scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage source = photo.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        masks::clearCache();
        QImage preview;
        {
            const masks::CacheLayers caching;
            preview = developPhoto(source, edits);
        }
        Adjustments without = edits;
        without.spots.clear();
        const QImage unretouched = developPhoto(source, without);
        // Near the targets: the spots changed them, alike in both.
        double worst = 0, sum = 0, n = 0;
        for (const auto &s : edits.spots) {
            const QPoint at(int(s.target.x() * small.width()), int(s.target.y() * small.height()));
            QVERIFY2(std::abs(qRed(preview.pixel(at)) - qRed(unretouched.pixel(at))) > 10,
                     qPrintable(QString("%1 %2 %3").arg(s.target.x()).arg(qRed(preview.pixel(at))).arg(qRed(unretouched.pixel(at)))));
            for (int y = at.y() - 6; y <= at.y() + 6; ++y)
                for (int x = at.x() - 6; x <= at.x() + 6; ++x) {
                    const int d = std::abs(qRed(preview.pixel(x, y)) - qRed(exported.pixel(x, y)));
                    worst = std::max(worst, double(d));
                    sum += d, ++n;
                }
        }
        const QString report = QString("worst %1 mean %2").arg(worst).arg(sum / n);
        QVERIFY2(sum / n < 6, qPrintable(report));
        QVERIFY2(worst < 40, qPrintable(report));
        // Everywhere: as close as the photo's grain lets a downscale be.
        double total = 0;
        for (int y = 0; y < small.height(); ++y)
            for (int x = 0; x < small.width(); ++x)
                total += std::abs(qRed(preview.pixel(x, y)) - qRed(exported.pixel(x, y)));
        QVERIFY2(total / (small.width() * small.height()) < 3, qPrintable(QString::number(total / (small.width() * small.height()))));
        // The export's partial mask layers match its own whole layers: the masks see the healed photo.
        Adjustments onlySpots = edits;
        onlySpots.masks.clear();
        Adjustments oneMask = onlySpots;
        oneMask.masks = {mask};
        const QImage got = developBasePhoto(photo, oneMask);
        const QImage base = developBasePhoto(photo, onlySpots);
        const QImage layer = developBasePhoto(photo, masks::localEdits(onlySpots, mask));
        QImage expected = base;
        masks::blend(expected, base, layer, QPoint(0, 0), expected.rect(), mask);
        QCOMPARE(maxDifference(got, expected, [](int, int) { return true; }), 0);
        masks::clearCache();
    }

    void spotsApplyBeforeTheTone() {
        // Spots work on the lens-corrected photo before the tone: developing with them is developing
        // the photo retouched first. Masks, a range mask weighing the photo too, see it healed.
        const QImage photo = retouchFixture(QSize(600, 400), {{{150, 100}, 6}, {{420, 260}, 8}});
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 60;
        edits.values[Adjustments::Contrast] = 40;
        edits.values[Adjustments::Shadows] = 30;
        edits.curves[0] = {{0, 0}, {90, 60}, {255, 255}};
        auto radial = radialMask({0.25, 0.25}, 0.1, 50);
        auto dark = luminanceMask(0, 30, 0, 10, 80);
        dark.id = "2";
        edits.masks = {radial, dark};
        edits.spots = {spot(Adjustments::Spot::Heal, {0.25, 0.25}, {0.35, 0.3}, 0.03),
                       spot(Adjustments::Spot::Clone, {0.7, 0.65}, {0.6, 0.5}, 0.035, 20, 90)};
        for (const bool cached : {false, true}) {
            masks::clearCache();
            QImage got;
            {
                std::optional<masks::CacheLayers> caching;
                if (cached)
                    caching.emplace();
                got = developBasePhoto(photo, edits);
            }
            QImage retouched = photo.convertToFormat(QImage::Format_ARGB32);
            retouch::apply(retouched, edits.spots);
            Adjustments without = edits;
            without.spots.clear();
            const QImage expected = developBasePhoto(retouched, without);
            QCOMPARE(maxDifference(got, expected, [](int, int) { return true; }), 0);
            // And the dust is gone where the dark range would have brightened it.
            Adjustments unhealed = without;
            QVERIFY(maxDifference(got, developBasePhoto(photo, unhealed), [](int, int) { return true; }) > 50);
        }
        masks::clearCache();
    }

    void cachesFollowSpots() {
        // The preview's caches (issue #24): a mask layer is developed from the retouched photo, so
        // moving, adding, or removing a spot develops the layers again rather than reusing one with
        // the old spots; brush maps don't depend on them. Each develop under the cache equals one
        // without it.
        const QImage photo = retouchFixture(QSize(600, 400), {{{150, 100}, 6}, {{450, 300}, 6}});
        Adjustments edits;
        edits.values[Adjustments::Contrast] = 10;
        auto radial = radialMask({0.25, 0.25}, 0.2, 50);
        auto brush = brushMask({brushStroke({{0.2, 0.2}, {0.3, 0.3}}, 0.05, 50, 100)}, 40);
        brush.id = "2";
        edits.masks = {radial, brush};
        masks::clearCache();
        const auto check = [&](const Adjustments &with, const QString &what) {
            QImage cached;
            {
                const masks::CacheLayers caching;
                cached = developBasePhoto(photo, with);
            }
            const QImage fresh = developBasePhoto(photo, with);
            QVERIFY2(maxDifference(cached, fresh, [](int, int) { return true; }) == 0, qPrintable(what));
        };
        check(edits, "no spots");
        const int brushPaints = masks::fullBrushPaints();
        edits.spots = {spot(Adjustments::Spot::Heal, {0.25, 0.25}, {0.4, 0.25}, 0.03)};
        check(edits, "a spot");
        edits.spots[0].source = {0.25, 0.45};
        check(edits, "its source moved");
        edits.spots[0].target = {0.75, 0.75};
        check(edits, "its target moved");
        edits.spots.push_back(spot(Adjustments::Spot::Clone, {0.25, 0.25}, {0.1, 0.1}, 0.02));
        check(edits, "a second");
        edits.spots.clear();
        check(edits, "none again");
        QCOMPARE(masks::fullBrushPaints(), brushPaints);
        masks::clearCache();
    }

    // The view's gray over the pixels within radius of center, as the mean and the most.
    static std::pair<double, int> spotViewAround(const QImage &view, QPointF center, double radius) {
        double sum = 0, n = 0;
        int most = 0;
        for (int y = int(center.y() - radius) - 1; y <= int(center.y() + radius) + 1; ++y)
            for (int x = int(center.x() - radius) - 1; x <= int(center.x() + radius) + 1; ++x)
                if (x >= 0 && y >= 0 && x < view.width() && y < view.height() &&
                    std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) < radius) {
                    const int gray = qRed(view.pixel(x, y));
                    sum += gray, ++n, most = std::max(most, gray);
                }
        return {sum / n, most};
    }

    void spotViewShowsDust() {
        // Visualize spots (issue #24, slice 2): mid-gray where the photo is smooth, a gradient
        // included; a speck of dust white, on a gradient and on texture; once healed, gone.
        const QSize size(640, 420);
        QImage smooth(size, QImage::Format_ARGB32);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int tone = 60 + 150 * x / size.width() + 20 * y / size.height();
                const bool dust = std::hypot(x + 0.5 - 200, y + 0.5 - 150) < 4;
                smooth.setPixel(x, y, dust ? qRgb(tone - 50, tone - 50, tone - 50) : qRgb(tone, tone, tone));
            }
        const int threshold = spotview::DefaultThreshold;
        const QImage view = spotview::visualize(smooth, threshold);
        QCOMPARE(view.size(), size);
        QCOMPARE(view.format(), QImage::Format_ARGB32);
        QVERIFY(spotViewAround(view, {200, 150}, 3).second > 220);
        // Away from the speck, every pixel is mid-gray.
        for (int y = 0; y < size.height(); y += 7)
            for (int x = 0; x < size.width(); x += 7)
                if (std::hypot(x + 0.5 - 200, y + 0.5 - 150) > 30)
                    QCOMPARE(view.pixel(x, y), qRgb(128, 128, 128));

        // On texture: the grainy ramp, the speck far above the grain.
        const QPointF center(300, 200);
        const QImage textured = retouchFixture(QSize(600, 400), {{center, 5}});
        const QImage clean = retouchFixture(QSize(600, 400));
        const auto [grainMean, grainMost] = spotViewAround(spotview::visualize(clean, threshold), center, 30);
        const auto [dustMean, dustMost] = spotViewAround(spotview::visualize(textured, threshold), center, 5);
        const QString report = QString("grain mean %1 most %2, dust mean %3 most %4")
                                   .arg(grainMean).arg(grainMost).arg(dustMean).arg(dustMost);
        QVERIFY2(grainMean < 135 && dustMean > 220 && dustMost == 255, qPrintable(report));
        // Healed, the speck is gone from the view: no brighter there than the grain is.
        QImage healed = textured;
        const double half = 0.5 * std::hypot(600.0, 400.0);
        retouch::apply(healed, {spot(Adjustments::Spot::Heal, {0.5, 0.5}, {260.0 / 600, 0.5}, 9 / half, 30)});
        const auto [healedMean, healedMost] = spotViewAround(spotview::visualize(healed, threshold), center, 12);
        QVERIFY2(healedMean < grainMean + 6 && healedMost < 255,
                 qPrintable(report + QString(", healed mean %1 most %2").arg(healedMean).arg(healedMost)));
    }

    void spotViewIsAPureFunctionWithAMonotoneThreshold() {
        // The view depends only on the image and the threshold, leaves the image as it was, keeps
        // alpha, and each pixel's gray never rises as the threshold does.
        QImage photo = retouchFixture(QSize(400, 300), {{{100, 100}, 4}, {{300, 200}, 2}});
        photo.setPixel(5, 5, qRgba(20, 30, 40, 0));
        const QImage before = photo.copy();
        const QImage a = spotview::visualize(photo, 30), b = spotview::visualize(photo, 30);
        QCOMPARE(a, b);
        QCOMPARE(photo, before);
        QCOMPARE(qAlpha(a.pixel(5, 5)), 0);
        QCOMPARE(qAlpha(a.pixel(6, 6)), 255);
        QCOMPARE(spotview::visualize(photo.convertToFormat(QImage::Format_RGBA64), 30), a);
        QCOMPARE(spotview::visualize(photo, -5), spotview::visualize(photo, 0));
        QCOMPARE(spotview::visualize(photo, 500), spotview::visualize(photo, spotview::MaxThreshold));
        QImage last;
        qint64 previousSum = std::numeric_limits<qint64>::max();
        for (int t = 0; t <= spotview::MaxThreshold; t += 5) {
            const QImage view = spotview::visualize(photo, t);
            qint64 sum = 0;
            for (int y = 0; y < view.height(); ++y)
                for (int x = 0; x < view.width(); ++x) {
                    const int gray = qRed(view.pixel(x, y));
                    QVERIFY(gray >= 128);
                    if (!last.isNull())
                        QVERIFY2(gray <= qRed(last.pixel(x, y)), qPrintable(QString("%1 at %2,%3").arg(t).arg(x).arg(y)));
                    sum += gray;
                }
            QVERIFY(sum <= previousSum);
            previousSum = sum;
            last = view;
        }
        // At 0 the grain shows; at the most it doesn't, but the specks still do.
        QVERIFY(spotViewAround(spotview::visualize(photo, 0), {200, 150}, 40).first > 140);
        const QImage strict = spotview::visualize(photo, spotview::MaxThreshold);
        QCOMPARE(spotViewAround(strict, {200, 150}, 40).second, 128);
        QCOMPARE(spotViewAround(strict, {100, 100}, 4).second, 255);
        // The box scales with the photo, so fit and 1:1 show the same features.
        QCOMPARE(spotview::radius({200, 120}), 2);
        QCOMPARE(spotview::radius({1280, 853}), 10);
        QCOMPARE(spotview::radius({6000, 4000}), 47);
    }

    void spotViewTimes() {
        // Performance (issue #24, slice 2): the view of a preview and of a 24 MP 1:1 photo. Reported,
        // not judged, beyond a generous bound.
        QStringList report;
        for (const QSize size : {QSize(1280, 853), QSize(2560, 1707), QSize(6000, 4000)}) {
            const QImage photo = retouchFixture(size);
            double best = 1e9;
            for (int i = 0; i < 3; ++i) {
                QElapsedTimer timer;
                timer.start();
                spotview::visualize(photo, spotview::DefaultThreshold);
                best = std::min(best, double(timer.nsecsElapsed()) / 1e6);
            }
            report << QString("spot view %1x%2: %3 ms").arg(size.width()).arg(size.height()).arg(best, 0, 'f', 1);
            QVERIFY(best < 20000);
        }
        qInfo().noquote() << report.join("\n");
    }

    // An eye (issue #24, slice 3) at center: a pupil of pupilRadius in pupil color, an iris to twice
    // that, the eye's white, an eyelid ring, and skin, all with a little grain.
    static QImage eyeFixture(QSize size, QPointF center, double pupilRadius, QRgb pupil,
                             QRgb irisColor = qRgb(110, 70, 40)) {
        QImage image(size, QImage::Format_ARGB32);
        const double iris = 2 * pupilRadius;
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const double d = std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
                QRgb c = d < pupilRadius ? pupil
                         : d < iris      ? irisColor
                         : d < 1.15 * iris ? qRgb(225, 220, 215)
                         : d < 1.45 * iris ? qRgb(165, 112, 92)
                                           : qRgb(200, 150, 120);
                const int g = grain(x, y) / 4;
                image.setPixel(x, y, qRgb(std::clamp(qRed(c) + g, 0, 255), std::clamp(qGreen(c) + g, 0, 255),
                                          std::clamp(qBlue(c) + g, 0, 255)));
            }
        return image;
    }
    static Adjustments::Spot eye(Adjustments::Spot::Type type, QPointF target, double size, int pupil, int darken = 50,
                                 bool catchlight = false) {
        Adjustments::Spot s;
        s.type = type;
        s.target = target;
        s.source = target;
        s.size = size;
        s.pupil = pupil;
        s.darken = darken;
        s.catchlight = catchlight;
        return s;
    }

    void redEyeNeutralizesOnlyTheRedPupil() {
        // Acceptance (issue #24, slice 3): a red eye spot circled around the whole eye neutralizes and
        // darkens the red pupil, a deep red or an orange one, and leaves the iris, the eye's white,
        // the eyelid, and the skin within a level or two, though the pupil's reach covers them; every
        // pixel outside its circle is exactly as it was; 8 and 16 bits agree.
        const QSize size(400, 300);
        const QPointF center(200, 150);
        const double half = 0.5 * std::hypot(400.0, 300.0);
        // PR #218 review: irises of every color, where red doesn't stand above green and blue, score
        // nothing (green, hazel, blue, purple, gray; the old formula darkened them to a neutral).
        const std::vector<std::pair<QRgb, QRgb>> cases{
            {qRgb(200, 40, 45), qRgb(110, 70, 40)},  {qRgb(200, 90, 70), qRgb(110, 70, 40)},
            {qRgb(210, 40, 75), qRgb(110, 70, 40)},  {qRgb(200, 40, 45), qRgb(90, 140, 60)},
            {qRgb(200, 40, 45), qRgb(70, 90, 60)},   {qRgb(200, 40, 45), qRgb(100, 200, 50)},
            {qRgb(200, 40, 45), qRgb(60, 100, 160)}, {qRgb(200, 40, 45), qRgb(100, 80, 150)},
            {qRgb(200, 40, 45), qRgb(120, 120, 120)}, {qRgb(200, 90, 70), qRgb(140, 110, 60)}};
        for (const auto &[red, iris] : cases) {
            const QImage photo = eyeFixture(size, center, 9, red, iris);
            const auto corrected = [&](int darken, bool deep) {
                QImage image = deep ? photo.convertToFormat(QImage::Format_RGBA64) : photo;
                retouch::apply(image, {eye(Adjustments::Spot::RedEye, {0.5, 0.5}, 32 / half, 85, darken)});
                return image.convertToFormat(QImage::Format_ARGB32);
            };
            const QImage image = corrected(50, false);
            const QString color = QString::number(red, 16) + " in " + QString::number(iris, 16);
            double worstOutside = 0;
            for (int y = 100; y < 200; ++y)
                for (int x = 150; x < 250; ++x) {
                    const double d = std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
                    const QRgb was = photo.pixel(x, y), now = image.pixel(x, y);
                    if (d < 7) {
                        QVERIFY2(std::abs(qRed(now) - qGreen(now)) <= 3 && std::abs(qRed(now) - qBlue(now)) <= 3,
                                 qPrintable(color + QString(" pupil %1,%2 %3").arg(x).arg(y).arg(now, 0, 16)));
                        QVERIFY2(qRed(now) <= (qGreen(was) + qBlue(was)) / 2 * 0.6 + 2, qPrintable(color));
                    } else if (d > 11) {
                        worstOutside = std::max({worstOutside, double(std::abs(qRed(now) - qRed(was))),
                                                 double(std::abs(qGreen(now) - qGreen(was))),
                                                 double(std::abs(qBlue(now) - qBlue(was)))});
                    }
                    if (d >= 32)
                        QCOMPARE(now, was);
                }
            QVERIFY2(worstOutside <= 2, qPrintable(color + QString(" outside the pupil: %1").arg(worstOutside)));
            QVERIFY(maxDifference(corrected(50, true), image, [](int, int) { return true; }) <= 1);
            // Darken: from the pixel's own green and blue at 0 to a fifth of them at 100.
            const QRgb light = corrected(0, false).pixel(200, 150), dark = corrected(100, false).pixel(200, 150);
            const double own = (qGreen(photo.pixel(200, 150)) + qBlue(photo.pixel(200, 150))) / 2.0;
            QVERIFY2(std::abs(qRed(light) - own) <= 1 && std::abs(qRed(dark) - own / 5) <= 1,
                     qPrintable(QString("%1 %2 %3").arg(qRed(light)).arg(qRed(dark)).arg(own)));
        }
    }

    void petEyeDarkensEyeshineOfAnyColor() {
        // Acceptance (issue #24, slice 3): a pet eye spot fills green eyeshine with a dark neutral,
        // leaving the iris beyond the pupil's reach exactly as it was; the catchlight adds a highlight
        // up and to the left; 8 and 16 bits agree.
        const QSize size(400, 300);
        const QPointF center(200, 150);
        const double half = 0.5 * std::hypot(400.0, 300.0);
        for (const QRgb shine : {qRgb(60, 220, 120), qRgb(230, 220, 120), qRgb(240, 240, 240)}) {
            const QImage photo = eyeFixture(size, center, 10, shine);
            const auto corrected = [&](bool catchlight, bool deep) {
                QImage image = deep ? photo.convertToFormat(QImage::Format_RGBA64) : photo;
                retouch::apply(image, {eye(Adjustments::Spot::PetEye, {0.5, 0.5}, 25 / half, 44, 50, catchlight)});
                return image.convertToFormat(QImage::Format_ARGB32);
            };
            const QImage plain = corrected(false, false);
            for (int y = 120; y < 180; ++y)
                for (int x = 170; x < 230; ++x) {
                    const double d = std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
                    const QRgb now = plain.pixel(x, y);
                    if (d < 8.5) {
                        QVERIFY2(qRed(now) == qGreen(now) && qGreen(now) == qBlue(now) && qRed(now) < 45,
                                 qPrintable(QString("%1 at %2,%3: %4").arg(shine, 0, 16).arg(x).arg(y).arg(now, 0, 16)));
                    } else if (d > 11.2) {
                        QCOMPARE(now, photo.pixel(x, y));
                    }
                }
            // The catchlight: 0.35 of the pupil's radius (11) up and to the left.
            const QPoint light(int(200 - 0.35 * 11), int(150 - 0.35 * 11));
            QVERIFY(qRed(corrected(true, false).pixel(light)) > 200);
            QVERIFY(qRed(plain.pixel(light)) < 45);
            QCOMPARE(corrected(true, false).pixel(200 + 5, 150 + 5), plain.pixel(200 + 5, 150 + 5));
            QVERIFY(maxDifference(corrected(true, true), corrected(true, false), [](int, int) { return true; }) <= 1);
        }
    }

    void petEyeKeepsTextureAndDarkPupils() {
        // PR #218 review: a little of the pupil's texture stays (a tenth of its luminance), and a pupil
        // already darker than the fill isn't lifted.
        const QSize size(200, 200);
        const double half = 0.5 * std::hypot(200.0, 200.0);
        QImage photo(size, QImage::Format_ARGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 200; ++x)
                photo.setPixel(x, y, x < 100 ? ((x / 3 + y / 3) % 2 ? qRgb(40, 230, 120) : qRgb(20, 110, 60))
                                             : qRgb(4, 6, 5));
        QImage out = photo;
        retouch::apply(out, {eye(Adjustments::Spot::PetEye, {0.25, 0.5}, 30 / half, 80),
                             eye(Adjustments::Spot::PetEye, {0.75, 0.5}, 30 / half, 80)});
        // The texture: bright and dark cells about a tenth of their luminance apart.
        int bright = 0, dark = 255;
        for (int y = 90; y < 110; ++y)
            for (int x = 40; x < 60; ++x) {
                const QRgb now = out.pixel(x, y);
                QVERIFY(qRed(now) == qGreen(now) && qGreen(now) == qBlue(now));
                bright = std::max(bright, qRed(now));
                dark = std::min(dark, qRed(now));
            }
        QVERIFY2(bright - dark >= 8 && bright < 45, qPrintable(QString("%1 %2").arg(bright).arg(dark)));
        // The dark pupil: never brighter than its own luminance.
        for (int y = 90; y < 110; ++y)
            for (int x = 140; x < 160; ++x)
                QVERIFY2(qRed(out.pixel(x, y)) <= 6 && qGreen(out.pixel(x, y)) <= 6,
                         qPrintable(QString::number(out.pixel(x, y), 16)));
    }

    // The middle of the pixels within radius of center whose green is over 200: a pet eye's
    // catchlight on a dark pupil.
    static QPointF brightestGreen(const QImage &image, QPointF center, double radius) {
        QPointF sum;
        int count = 0;
        for (int y = int(center.y() - radius); y <= int(center.y() + radius); ++y)
            for (int x = int(center.x() - radius); x <= int(center.x() + radius); ++x)
                if (x >= 0 && y >= 0 && x < image.width() && y < image.height() &&
                    std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y()) < radius && qGreen(image.pixel(x, y)) > 200) {
                    sum += QPointF(x + 0.5, y + 0.5);
                    ++count;
                }
        return count ? sum / count : QPointF(-1000, -1000);
    }

    void petEyeCatchlightTurnsWithThePhoto() {
        // PR #218 re-review (coordinator's decision): the catchlight is a reflection in the photo, up
        // and to the left of the pupil in the photo as captured; a turn or a flip takes it where it
        // takes that place, like every other pixel. A pupil off the middle, so a wrong turn shows.
        const QSize size(400, 300);
        const double half = 0.5 * std::hypot(400.0, 300.0);
        const QPointF pupil(160, 120);
        const QImage photo = eyeFixture(size, pupil, 20, qRgb(60, 220, 120));
        const QPointF unturned = pupil + QPointF(-0.35, -0.35) * 24;
        struct Turn { int rotation; bool flipH, flipV; };
        for (const Turn turn : {Turn{0, false, false}, Turn{1, false, false}, Turn{2, false, false},
                                Turn{3, false, false}, Turn{0, true, false}, Turn{0, false, true},
                                Turn{1, true, false}}) {
            Adjustments edits;
            edits.rotation = turn.rotation;
            edits.flipHorizontal = turn.flipH;
            edits.flipVertical = turn.flipV;
            edits.spots = {eye(Adjustments::Spot::PetEye, {0.4, 0.4}, 40 / half, 60, 50, true)};
            const QImage shown = developBasePhoto(photo, edits);
            const QTransform orient = masks::orientTransform(QSizeF(size), edits);
            const QPointF expected = orient.map(unturned), middle = orient.map(pupil);
            const QPointF lit = brightestGreen(shown, middle, 20);
            QVERIFY2(std::hypot(lit.x() - expected.x(), lit.y() - expected.y()) < 1,
                     qPrintable(QString("turn %1 flips %2 %3: at %4,%5, expected %6,%7")
                                    .arg(turn.rotation).arg(turn.flipH).arg(turn.flipV)
                                    .arg(lit.x()).arg(lit.y()).arg(expected.x()).arg(expected.y())));
        }
    }

    void catchlightUnderAMaskCachesRight() {
        // PR #218 re-review: a pet eye with its catchlight under a mask, turned and flipped, develops
        // under the mask-layer cache as it does fresh, with the catchlight in the same place.
        const QSize size(600, 400);
        const double half = 0.5 * std::hypot(600.0, 400.0);
        const QImage photo = eyeFixture(size, {150, 100}, 20, qRgb(60, 220, 120));
        Adjustments edits;
        edits.masks = {radialMask({0.25, 0.25}, 0.2, 50)};
        edits.spots = {eye(Adjustments::Spot::PetEye, {0.25, 0.25}, 40 / half, 60, 50, true)};
        masks::clearCache();
        for (const auto &[rotation, flip] : {std::pair{0, false}, std::pair{1, false}, std::pair{1, true},
                                             std::pair{2, true}, std::pair{0, false}}) {
            edits.rotation = rotation;
            edits.flipHorizontal = flip;
            QImage cached;
            {
                const masks::CacheLayers caching;
                cached = developBasePhoto(photo, edits);
            }
            const QImage fresh = developBasePhoto(photo, edits);
            QVERIFY2(maxDifference(cached, fresh, [](int, int) { return true; }) == 0,
                     qPrintable(QString("turn %1 flip %2").arg(rotation).arg(flip)));
        }
        masks::clearCache();
    }

    void eyesPreviewMatchesExport() {
        // Issue #24, slice 3: eye spots develop alike in a preview and in an export above
        // maxCachedPixels, with heal spots in order, before the tone.
        const QSize size(3000, 2000), small(600, 400);
        QVERIFY(qint64(size.width()) * size.height() > masks::maxCachedPixels);
        QImage photo = eyeFixture(size, {900, 1000}, 40, qRgb(210, 40, 45));
        const QImage pet = eyeFixture(size, {2100, 1000}, 40, qRgb(60, 220, 120));
        for (int y = 0; y < 2000; ++y)
            std::memcpy(photo.scanLine(y) + 1500 * 4, pet.constScanLine(y) + 1500 * 4, 1500 * 4);
        const double half = 0.5 * std::hypot(3000.0, 2000.0);
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 30;
        edits.values[Adjustments::Contrast] = 20;
        edits.spots = {spot(Adjustments::Spot::Heal, {0.1, 0.1}, {0.2, 0.2}, 0.02),
                       eye(Adjustments::Spot::RedEye, {0.3, 0.5}, 110 / half, 80, 60),
                       eye(Adjustments::Spot::PetEye, {0.7, 0.5}, 110 / half, 40, 50, true)};
        const QImage exported = developPhoto(photo, edits).scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QImage preview;
        masks::clearCache();
        {
            const masks::CacheLayers caching;
            preview = developPhoto(photo.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), edits);
        }
        Adjustments without = edits;
        without.spots.clear();
        const QImage plain = developPhoto(photo.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), without);
        double sum = 0, n = 0, worst = 0;
        for (const QPoint at : {QPoint(180, 200), QPoint(420, 200)}) {
            QVERIFY(std::abs(qRed(preview.pixel(at)) - qRed(plain.pixel(at))) > 40 ||
                    std::abs(qGreen(preview.pixel(at)) - qGreen(plain.pixel(at))) > 40);
            for (int y = at.y() - 12; y <= at.y() + 12; ++y)
                for (int x = at.x() - 12; x <= at.x() + 12; ++x)
                    for (const auto channel : std::array<int (*)(QRgb), 3>{qRed, qGreen, qBlue}) {
                        const int d = std::abs(channel(preview.pixel(x, y)) - channel(exported.pixel(x, y)));
                        worst = std::max(worst, double(d));
                        sum += d, ++n;
                    }
        }
        const QString report = QString("worst %1 mean %2").arg(worst).arg(sum / n);
        QVERIFY2(sum / n < 6 && worst < 60, qPrintable(report));
        masks::clearCache();
    }

    void retouchRenderTimes() {
        // Performance (issue #24): a preview's develop and a 24 MP export with 1, 50, and 500 spots.
        // Reported, not judged, beyond a generous bound, since machines differ.
        const auto withSpots = [](int count) {
            Adjustments edits;
            edits.values[Adjustments::Contrast] = 15;
            for (int i = 0; i < count; ++i) {
                const double x = 0.05 + 0.9 * ((i * 37) % 101) / 100.0, y = 0.05 + 0.9 * ((i * 61) % 97) / 96.0;
                edits.spots.push_back(spot(i % 3 ? Adjustments::Spot::Heal : Adjustments::Spot::Clone, {x, y},
                                           {std::clamp(x + 0.04, 0.0, 1.0), y}, 0.02));
            }
            return edits;
        };
        const auto timed = [](const QImage &photo, const Adjustments &edits) {
            QElapsedTimer timer;
            timer.start();
            developBasePhoto(photo, edits);
            return double(timer.nsecsElapsed()) / 1e6;
        };
        const QImage preview = retouchFixture(QSize(1280, 853));
        const QImage large = retouchFixture(QSize(6000, 4000));
        QStringList report;
        report << QString("no spots: preview 1280x853 %1 ms, export 6000x4000 %2 ms")
                      .arg(timed(preview, withSpots(0)), 0, 'f', 1).arg(timed(large, withSpots(0)), 0, 'f', 0);
        for (const int count : {1, 50, 500}) {
            const double small = timed(preview, withSpots(count)), big = timed(large, withSpots(count));
            report << QString("%1 spots (size 0.02): preview 1280x853 %2 ms, export 6000x4000 %3 ms")
                          .arg(count).arg(small, 0, 'f', 1).arg(big, 0, 'f', 0);
            QVERIFY(big < 60000);
        }
        // The largest spots, 500 of them: the bound on a photo's work.
        Adjustments largest = withSpots(500);
        for (auto &s : largest.spots)
            s.size = Adjustments::Spot::MaxSize;
        const double worst = timed(large, largest);
        report << QString("500 spots (size 0.1, the largest): export 6000x4000 %1 ms").arg(worst, 0, 'f', 0);
        QVERIFY(worst < 120000);
        // Eye spots (slice 3): 50 and 500, half red and half pet eyes, and 500 of the largest.
        const auto withEyes = [&](int count, double size) {
            Adjustments edits = withSpots(count);
            for (int i = 0; i < count; ++i) {
                auto &s = edits.spots[std::size_t(i)];
                s.type = i % 2 ? Adjustments::Spot::RedEye : Adjustments::Spot::PetEye;
                s.source = s.target;
                s.size = size;
                s.catchlight = i % 4 == 0;
            }
            return edits;
        };
        for (const int count : {50, 500}) {
            const double small = timed(preview, withEyes(count, 0.02)), big = timed(large, withEyes(count, 0.02));
            report << QString("%1 eye spots (size 0.02): preview 1280x853 %2 ms, export 6000x4000 %3 ms")
                          .arg(count).arg(small, 0, 'f', 1).arg(big, 0, 'f', 0);
            QVERIFY(big < 60000);
        }
        const double eyesWorst = timed(large, withEyes(500, Adjustments::Spot::MaxSize));
        report << QString("500 eye spots (size 0.1): export 6000x4000 %1 ms").arg(eyesWorst, 0, 'f', 0);
        QVERIFY(eyesWorst < 120000);
        // Placing a spot: the source search at the preview's size.
        QElapsedTimer timer;
        timer.start();
        for (const double size : {0.005, 0.02, 0.1}) {
            const double half = 0.5 * std::hypot(1280.0, 853.0);
            retouch::findSource(preview, QPointF(640, 426), size * half);
        }
        report << QString("source search at 1280x853, sizes 0.005, 0.02, 0.1: %1 ms in all").arg(double(timer.nsecsElapsed()) / 1e6, 0, 'f', 1);
        qInfo().noquote() << report.join("\n");
    }

};

QTEST_MAIN(ImagingTests)
#include "imaging_tests.moc"
