// Lens profiles from Lensfun (issue #18, slice 3); see lensprofile.h and docs/architecture.md.
#include "lensprofile.h"

#include <lensfun/lensfun.h>

#include <QByteArray>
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

bool sameCrop(double stored, float crop) {
    return std::abs(stored - double(crop)) < 0.0006;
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
}  // namespace

bool databaseLoaded() {
    return database() != nullptr;
}

Match match(const QString &make, const QString &model, const QString &lens, std::optional<double> focalLength,
            std::optional<double> aperture) {
    Match result;
    const lfDatabase *db = database();
    const QString lensText = lens.trimmed();
    const QByteArray lensName = lensText.toUtf8();
    if (!db || lensName.isEmpty())
        return result;
    Adjustments::LensProfileChoice choice;
    {
        const Lock lock(lensfunLock);
        const LensfunList<const lfCamera *> cameras(db->FindCameras(make.trimmed().toUtf8().constData(),
                                                                    model.trimmed().toUtf8().constData()));
        const lfCamera *camera =
            cameras && !make.trimmed().isEmpty() && !model.trimmed().isEmpty() ? cameras.get()[0] : nullptr;
        // The strict search, best first. With the camera known, only lenses for its mount, calibrated
        // on a sensor no smaller than its.
        const LensfunList<const lfLens *> lenses(db->FindLenses(camera, nullptr, lensName.constData(), 0));
        if (!lenses || !lenses.get()[0])
            return result;
        const lfLens *best = lenses.get()[0];
        // The same lens may come back once per calibrated sensor size; another name is another lens.
        bool unique = true, oneCrop = true;
        for (const lfLens *const *other = lenses.get(); *other; ++other) {
            const bool sameName = QByteArray((*other)->Model) == QByteArray(best->Model);
            unique = unique && sameName;
            oneCrop = oneCrop && (!sameName || (*other)->CropFactor == best->CropFactor);
        }
        // Exact: the only lens of that name, or the best's name is the photo's, with or without its
        // maker in front. Without the camera, which calibration fits is a guess when there are
        // several, so that is loose too.
        const QByteArray bestName = normalized(QString::fromUtf8(best->Model)), photoName = normalized(lensText);
        const QByteArray maker = normalized(QString::fromUtf8(best->Maker ? best->Maker : ""));
        const bool named = bestName == photoName || bestName == maker + photoName;
        result.quality = (unique || named) && (camera || oneCrop) ? MatchQuality::Exact : MatchQuality::Loose;
        result.name = QString::fromUtf8(best->Model);
        choice.maker = QString::fromUtf8(best->Maker ? best->Maker : "").left(Adjustments::LensProfileChoice::MaxName);
        choice.model = result.name;
        choice.cropFactor = rounded(best->CropFactor, 0.001);
        // Without the camera in the database, the photo is taken to fill the sensor the profile was
        // measured on.
        choice.cameraCropFactor = rounded(camera && camera->CropFactor > 0 ? camera->CropFactor : best->CropFactor, 0.001);
    }
    if (!focalLength || !(*focalLength > 0))
        return result;
    choice.focalLength = rounded(*focalLength, 0.01);
    choice.aperture = aperture && *aperture > 0 ? rounded(*aperture, 0.01) : 0;
    if (!choice.valid())
        return result;
    // A profile with nothing to correct at this setting (only vignetting, and no f-number, say)
    // isn't offered: applying it would change nothing.
    if (!Correction::make(choice, QSize(64, 64))) {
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
    std::unique_ptr<lfModifier> modifier;
    ~Data() {
        const Lock lock(lensfunLock);
        modifier.reset();
    }
};

Correction::Correction(std::unique_ptr<Data> data) : m_data(std::move(data)) {}
Correction::~Correction() = default;

std::unique_ptr<Correction> Correction::make(const Adjustments::LensProfileChoice &choice, QSize size) {
    if (!choice.valid() || size.isEmpty())
        return nullptr;
    const lfLens *lens = findLens(choice);
    if (!lens)
        return nullptr;
    auto data = std::make_unique<Data>();
    int flags = 0;
    {
        const Lock lock(lensfunLock);
        data->modifier = std::make_unique<lfModifier>(lens, float(choice.cameraCropFactor), size.width(), size.height());
        int wanted = LF_MODIFY_DISTORTION | LF_MODIFY_TCA;
        // Lensfun's vignetting model depends on the aperture.
        if (choice.aperture > 0)
            wanted |= LF_MODIFY_VIGNETTING;
        // No scale: lens.cpp finds the one that keeps the frame filled with the manual corrections too.
        // Vignetting is evaluated as at a far focus, as Lensfun suggests when the distance is unknown.
        flags = data->modifier->Initialize(lens, LF_PF_F32, float(choice.focalLength), float(choice.aperture),
                                           1000.0f, 1.0f, lens->Type, wanted, false);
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
