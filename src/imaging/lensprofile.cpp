// Lens profiles from Lensfun (issue #18, slice 3); see lensprofile.h and docs/architecture.md.
#include "lensprofile.h"

#include <lensfun/lensfun.h>

#include <QByteArray>
#include <algorithm>
#include <utility>
#include <clocale>
#include <cmath>
#include <locale.h>
#include <memory>
#include <mutex>

namespace lensprofile {
namespace {
// Lensfun 0.3.4 isn't safe to use from several threads at once for anything but applying a built
// modifier: a search writes each candidate's score into the shared database entries and sorts them,
// guessing a lens name's parameters compiles static regular expressions and switches the process's
// LC_NUMERIC, constructing and destroying lens objects touches a static reference count, and
// loading switches the locale too. So loading, every search, and building and destroying a modifier
// hold this lock; only the modifier's Apply* calls, which Lensfun documents as thread-safe, run
// without it. Recursive, since a search may be the first use and load the database.
std::recursive_mutex lensfunLock;
using Lock = std::lock_guard<std::recursive_mutex>;

// Vignetting is evaluated as at a far focus, as Lensfun suggests when the distance is unknown.
constexpr float farFocus = 1000.0f;

// Lensfun's database, loaded once under the lock; nothing changes it afterwards.
const lfDatabase *database() {
    const Lock lock(lensfunLock);
    static const std::unique_ptr<lfDatabase> loaded = [] {
        auto db = std::make_unique<lfDatabase>();
        // The XML's numbers are read with the C library. Lensfun switches LC_NUMERIC to "C" itself
        // while parsing, but process-wide; this thread's own C locale also covers a library build
        // that doesn't, and keeps the parse independent of another thread changing it meanwhile.
        const locale_t c = newlocale(LC_ALL_MASK, "C", locale_t(0));
        const locale_t previous = c ? uselocale(c) : locale_t(0);
        const lfError error = db->Load();
        if (c) {
            uselocale(previous);
            freelocale(c);
        }
        return error == LF_NO_ERROR ? std::move(db) : nullptr;
    }();
    return loaded.get();
}

template <typename T>
struct LensfunFree {
    void operator()(T *list) const { lf_free(list); }
};
template <typename T>
using LensfunList = std::unique_ptr<T, LensfunFree<T>>;

// Stored values are rounded, so they read back from a recipe exactly and compare equal.
double rounded(double value, double step) {
    return std::round(value / step) * step;
}

}  // namespace

bool sameCropFactor(double a, double b) {
    return std::abs(a - b) < 0.0006;
}

namespace {
bool sameCrop(double stored, float crop) {
    return sameCropFactor(stored, double(crop));
}

// Letters and digits only, lowercase: "EF24-105mm f/4L IS USM" and "EF 24-105mm F4L IS USM" agree.
QByteArray normalized(const QString &name) {
    QByteArray out;
    for (const QChar c : name.toCaseFolded())
        if (c.isLetterOrNumber())
            out += QString(c).toUtf8();
    return out;
}

const lfLens *findLens(const Adjustments::LensProfileChoice &choice) {
    const lfDatabase *db = database();
    if (!db || choice.isEmpty())
        return nullptr;
    const Lock lock(lensfunLock);
    const QByteArray maker = choice.maker.toUtf8(), model = choice.model.toUtf8();
    for (const lfLens *const *lens = db->GetLenses(); lens && *lens; ++lens)
        if (QByteArray((*lens)->Model) == model && QByteArray((*lens)->Maker ? (*lens)->Maker : "") == maker &&
            sameCrop(choice.cropFactor, (*lens)->CropFactor))
            return *lens;
    return nullptr;
}
// Lensfun's enums as the recipe names them.
constexpr std::pair<lfLensType, const char *> lensTypes[] = {
    {LF_UNKNOWN, "unknown"},
    {LF_RECTILINEAR, "rectilinear"},
    {LF_FISHEYE, "fisheye"},
    {LF_PANORAMIC, "panoramic"},
    {LF_EQUIRECTANGULAR, "equirectangular"},
    {LF_FISHEYE_ORTHOGRAPHIC, "orthographic"},
    {LF_FISHEYE_STEREOGRAPHIC, "stereographic"},
    {LF_FISHEYE_EQUISOLID, "equisolid"},
    {LF_FISHEYE_THOBY, "thoby"},
};
constexpr std::pair<lfDistortionModel, const char *> distortionModels[] = {
    {LF_DIST_MODEL_POLY3, "poly3"}, {LF_DIST_MODEL_POLY5, "poly5"}, {LF_DIST_MODEL_PTLENS, "ptlens"}};
constexpr std::pair<lfTCAModel, const char *> tcaModels[] = {{LF_TCA_MODEL_LINEAR, "linear"}, {LF_TCA_MODEL_POLY3, "poly3"}};
constexpr std::pair<lfVignettingModel, const char *> vignettingModels[] = {{LF_VIGNETTING_MODEL_PA, "pa"}};

template <typename Enum, std::size_t N>
QString nameOf(const std::pair<Enum, const char *> (&names)[N], Enum value) {
    for (const auto &[known, name] : names)
        if (known == value)
            return QString::fromLatin1(name);
    return {};
}
template <typename Enum, std::size_t N>
std::optional<Enum> valueOf(const std::pair<Enum, const char *> (&names)[N], const QString &name) {
    for (const auto &[known, text] : names)
        if (name == QLatin1String(text))
            return known;
    return std::nullopt;
}

// The terms a model uses, as stored: each float exactly, as a double.
std::vector<double> storedTerms(const float *terms, int count) {
    return std::vector<double>(terms, terms + std::max(count, 0));
}

// The entry's numbers at a focal length and f-number (0 for none, which leaves out the vignetting),
// as Lensfun interpolates them, at a far focus. Under the lock.
Adjustments::LensCalibration calibrationOf(const lfLens *lens, float focal, float aperture) {
    Adjustments::LensCalibration result;
    result.lensType = nameOf(lensTypes, lens->Type);
    result.aspectRatio = double(lens->AspectRatio);
    lfLensCalibDistortion distortion{};
    if (lens->InterpolateDistortion(focal, distortion)) {
        result.distortionModel = nameOf(distortionModels, distortion.Model);
        result.distortion = storedTerms(distortion.Terms, Adjustments::LensCalibration::termCount(
                                                              "distortion", result.distortionModel));
    }
    lfLensCalibTCA tca{};
    if (lens->InterpolateTCA(focal, tca)) {
        result.tcaModel = nameOf(tcaModels, tca.Model);
        result.tca = storedTerms(tca.Terms, Adjustments::LensCalibration::termCount("tca", result.tcaModel));
    }
    lfLensCalibVignetting vignetting{};
    if (aperture > 0 && lens->InterpolateVignetting(focal, aperture, farFocus, vignetting)) {
        result.vignettingModel = nameOf(vignettingModels, vignetting.Model);
        result.vignetting = storedTerms(vignetting.Terms, Adjustments::LensCalibration::termCount(
                                                              "vignetting", result.vignettingModel));
    }
    return result;
}

// A lens holding only the stored numbers, as calibrated at the stored setting: a modifier built from
// it corrects exactly as one from the database entry did (the same scale from the crop factor and
// aspect ratio, and single calibrations that interpolate to themselves). Under the lock.
std::unique_ptr<lfLens> storedLens(const Adjustments::LensProfileChoice &choice) {
    const auto &stored = choice.calibration;
    const auto type = valueOf(lensTypes, stored.lensType);
    if (!type)
        return nullptr;
    auto lens = std::make_unique<lfLens>();
    lens->CropFactor = float(choice.cropFactor);
    lens->AspectRatio = float(stored.aspectRatio);
    lens->Type = *type;
    const float focal = float(choice.focalLength);
    const auto fill = [](float *terms, int size, const std::vector<double> &values) {
        for (int i = 0; i < size; ++i)
            terms[i] = i < int(values.size()) ? float(values[std::size_t(i)]) : 0.0f;
    };
    if (const auto model = valueOf(distortionModels, stored.distortionModel)) {
        lfLensCalibDistortion distortion{*model, focal, {}};
        fill(distortion.Terms, 3, stored.distortion);
        lens->AddCalibDistortion(&distortion);
    }
    if (const auto model = valueOf(tcaModels, stored.tcaModel)) {
        lfLensCalibTCA tca{*model, focal, {}};
        fill(tca.Terms, 6, stored.tca);
        lens->AddCalibTCA(&tca);
    }
    if (const auto model = valueOf(vignettingModels, stored.vignettingModel); model && choice.aperture > 0) {
        lfLensCalibVignetting vignetting{*model, focal, float(choice.aperture), farFocus, {}};
        fill(vignetting.Terms, 3, stored.vignetting);
        lens->AddCalibVignetting(&vignetting);
    }
    return lens;
}
}  // namespace

bool databaseLoaded() {
    return database() != nullptr;
}

Match match(const QString &make, const QString &model, const QString &lens, std::optional<double> focalLength,
            std::optional<double> aperture, std::optional<double> focalLength35mm) {
    Match result;
    const lfDatabase *db = database();
    const QString lensText = lens.trimmed();
    const QByteArray lensName = lensText.toUtf8();
    if (!db || lensName.isEmpty())
        return result;
    const bool focal = focalLength && *focalLength > 0;
    Adjustments::LensProfileChoice choice;
    if (focal) {
        choice.focalLength = rounded(*focalLength, 0.01);
        choice.aperture = aperture && *aperture > 0 ? rounded(*aperture, 0.01) : 0;
    }
    const Lock lock(lensfunLock);
    const LensfunList<const lfCamera *> cameras(db->FindCameras(make.trimmed().toUtf8().constData(),
                                                                model.trimmed().toUtf8().constData()));
    const lfCamera *camera =
        cameras && !make.trimmed().isEmpty() && !model.trimmed().isEmpty() ? cameras.get()[0] : nullptr;
    // The strict search, best first. With the camera known, only lenses for its mount, calibrated on
    // a sensor no smaller than its.
    const LensfunList<const lfLens *> lenses(db->FindLenses(camera, nullptr, lensName.constData(), 0));
    if (!lenses || !lenses.get()[0])
        return result;
    const lfLens *best = lenses.get()[0];
    // Without the camera in the database, its crop factor from the photo's 35 mm equivalent focal
    // length, when it records one.
    std::optional<double> measuredCrop;
    if (!camera && focal && focalLength35mm && *focalLength35mm > 0) {
        const double crop = *focalLength35mm / *focalLength;
        if (crop >= 0.1 && crop <= 100)
            measuredCrop = crop;
    }
    // The same lens may come back once per calibrated sensor size; another name is another lens.
    // With a measured crop factor, Lensfun's convention picks the calibration: the largest crop
    // factor no larger than the camera's (with a little slack, since EXIF rounds the 35 mm focal
    // length to a whole mm), else the smallest larger one.
    bool unique = true, oneCrop = true;
    const lfLens *chosen = best;
    for (const lfLens *const *other = lenses.get(); *other; ++other) {
        const bool sameName = QByteArray((*other)->Model) == QByteArray(best->Model);
        unique = unique && sameName;
        oneCrop = oneCrop && (!sameName || (*other)->CropFactor == best->CropFactor);
        if (!sameName || !measuredCrop)
            continue;
        const double limit = *measuredCrop * 1.03, crop = (*other)->CropFactor, current = chosen->CropFactor;
        const bool fits = crop <= limit, currentFits = current <= limit;
        if (fits ? !currentFits || crop > current : !currentFits && crop < current)
            chosen = *other;
    }
    // Lensfun's own rule (its search drops a calibration on a sensor more than 4% larger than the
    // camera's): a calibration can't be stretched over a larger sensor. When even the chosen one is,
    // the measurement (a full-frame body with an APS-C-only lens, or bad EXIF) is ignored, as if the
    // photo didn't record it, and the match is loose: the photo says the profile doesn't fit.
    bool contradicted = false;
    if (measuredCrop && *measuredCrop < 0.96 * double(chosen->CropFactor)) {
        measuredCrop.reset();
        chosen = best;
        contradicted = true;
    }
    // Exact: the only lens of that name, or the best's name is the photo's, with or without its maker
    // in front. Without the camera or its measured crop factor, which calibration fits is a guess
    // when there are several, so that is loose.
    const QByteArray bestName = normalized(QString::fromUtf8(best->Model)), photoName = normalized(lensText);
    const QByteArray maker = normalized(QString::fromUtf8(best->Maker ? best->Maker : ""));
    const bool named = bestName == photoName || bestName == maker + photoName;
    result.quality =
        (unique || named) && (camera || measuredCrop || oneCrop) && !contradicted ? MatchQuality::Exact : MatchQuality::Loose;
    result.name = QString::fromUtf8(best->Model);
    if (!focal)
        return result;
    choice.maker = QString::fromUtf8(chosen->Maker ? chosen->Maker : "").left(Adjustments::LensProfileChoice::MaxName);
    choice.model = result.name;
    // Exactly the entry's (a float, so a double holds it): it names the entry and sets Lensfun's
    // scale, which a rounded value would shift for the few entries with more decimals.
    choice.cropFactor = double(chosen->CropFactor);
    // Without the camera in the database or a measured crop factor, the photo is taken to fill the
    // sensor the profile was measured on.
    choice.cameraCropFactor = rounded(camera && camera->CropFactor > 0 ? camera->CropFactor
                                      : measuredCrop                   ? *measuredCrop
                                                                       : chosen->CropFactor,
                                      0.001);
    choice.calibration = calibrationOf(chosen, float(choice.focalLength), float(choice.aperture));
    // Out of range EXIF numbers, or a profile with nothing to correct at this setting (only
    // vignetting, and no f-number, say): applying it would change nothing.
    const bool inRange = choice.focalLength >= 0.01 && choice.focalLength <= 10000 && (choice.aperture == 0 || (choice.aperture >= 0.1 && choice.aperture <= 1000)) &&
                         choice.cameraCropFactor >= 0.01 && choice.cameraCropFactor <= 100;
    if (!inRange) {
        result.unusableSetting = true;
        return result;
    }
    if (!choice.valid() || !Correction::make(choice, QSize(64, 64))) {
        result.correctsNothing = true;
        return result;
    }
    result.choice = choice;
    return result;
}

bool correctsSomething(const Adjustments::LensProfileChoice &choice) {
    return Correction::make(choice, QSize(64, 64)) != nullptr;
}

bool available(const Adjustments::LensProfileChoice &choice) {
    return findLens(choice) != nullptr;
}

struct Correction::Data {
    std::unique_ptr<lfLens> lens;
    std::unique_ptr<lfModifier> modifier;
    ~Data() {
        const Lock lock(lensfunLock);
        modifier.reset();
        lens.reset();
    }
};

Correction::Correction(std::unique_ptr<Data> data) : m_data(std::move(data)) {}
Correction::~Correction() = default;

std::unique_ptr<Correction> Correction::make(const Adjustments::LensProfileChoice &choice, QSize size) {
    if (!choice.valid() || size.isEmpty())
        return nullptr;
    auto data = std::make_unique<Data>();
    int flags = 0;
    {
        // From the stored numbers alone: the database isn't read.
        const Lock lock(lensfunLock);
        data->lens = storedLens(choice);
        if (!data->lens)
            return nullptr;
        const lfLens *lens = data->lens.get();
        data->modifier = std::make_unique<lfModifier>(lens, float(choice.cameraCropFactor), size.width(), size.height());
        int wanted = LF_MODIFY_DISTORTION | LF_MODIFY_TCA;
        // Lensfun's vignetting model depends on the aperture.
        if (choice.aperture > 0)
            wanted |= LF_MODIFY_VIGNETTING;
        // No scale: lens.cpp finds the one that keeps the frame filled with the manual corrections too.
        flags = data->modifier->Initialize(lens, LF_PF_F32, float(choice.focalLength), float(choice.aperture), farFocus,
                                           1.0f, lens->Type, wanted, false);
    }
    const bool moves = flags & (LF_MODIFY_DISTORTION | LF_MODIFY_TCA);
    const bool vignetting = flags & LF_MODIFY_VIGNETTING;
    if (!moves && !vignetting)
        return nullptr;
    auto correction = std::unique_ptr<Correction>(new Correction(std::move(data)));
    correction->m_moves = moves;
    correction->m_vignetting = vignetting;
    return correction;
}

std::array<float, 6> Correction::sources(double x, double y) const {
    alignas(16) float result[6] = {float(x), float(y), float(x), float(y), float(x), float(y)};
    if (m_moves)
        m_data->modifier->ApplySubpixelGeometryDistortion(float(x), float(y), 1, 1, result);
    return {result[0], result[1], result[2], result[3], result[4], result[5]};
}

double Correction::gain(double x, double y) const {
    if (!m_vignetting)
        return 1;
    // Lensfun corrects a pixel's value in place; the value 1 comes back as the gain.
    alignas(16) float value[4] = {1, 0, 0, 0};
    m_data->modifier->ApplyColorModification(value, float(x), float(y), 1, 1, LF_CR_1(INTENSITY), int(sizeof value));
    return value[0];
}

}  // namespace lensprofile
