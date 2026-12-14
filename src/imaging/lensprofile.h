#pragma once

#include "adjustments.h"

#include <QSize>
#include <QString>
#include <array>
#include <memory>
#include <optional>

// Lens profiles from Lensfun's database (issue #18, slice 3). Lensfun is linked privately: only Qt
// types appear here. The database is the system's (the lensfun package's data, and any update or
// user file Lensfun itself finds), loaded once on first use; Photo Lab bundles none. Lensfun isn't
// thread-safe, so every function here serializes its use of it behind one lock, and any thread may
// call them; only a built Correction's methods run concurrently.
namespace lensprofile {

// How a photo's lens matched the database. Lensfun's strict search wants every word of the photo's
// lens name in the profile's; it is Exact when it finds one lens name, or the best scoring one's
// name is the photo's lens name (letters and digits, ignoring case, with or without the maker in
// front), and, without the camera in the database, that lens has one calibration; Loose otherwise,
// offering the best scoring. Lensfun's looser search, which drops words, is never used: it matches
// unrelated lenses.
enum class MatchQuality { None, Loose, Exact };

struct Match {
    MatchQuality quality = MatchQuality::None;
    // The matched profile's name, as the database names it, whenever there is a match.
    QString name;
    // The profile evaluated at the photo's focal length and aperture, ready to store; empty when
    // there is no match, the photo doesn't record its focal length, or it corrects nothing then.
    Adjustments::LensProfileChoice choice;
    // The match corrects nothing at the photo's setting: say, a profile with only vignetting, and no
    // f-number recorded.
    bool correctsNothing = false;
};

// The profile for a photo from its EXIF camera make and model, lens model, focal length in mm, and
// f-number. Without a lens model there is no match. Safe on any thread.
Match match(const QString &make, const QString &model, const QString &lens, std::optional<double> focalLength,
            std::optional<double> aperture);

// Whether the database holds the stored profile: the entry with its maker, model, and calibration
// crop factor. An empty choice isn't.
bool available(const Adjustments::LensProfileChoice &choice);

// Whether the profile is in the database and corrects something at its setting.
bool correctsSomething(const Adjustments::LensProfileChoice &choice);

// Whether a database was found at all.
bool databaseLoaded();

// A stored profile's correction for an image of one size, from a Lensfun modifier built for it.
// Coordinates are pixel indices (a pixel's center is a whole number), as bilinear sampling uses.
// Building and destroying one take the Lensfun lock; sources and gain don't, and are safe to call
// from several threads at once (Lensfun documents its modifier's Apply* methods so).
class Correction {
public:
    // Null when the choice is empty, isn't in the database, or corrects nothing at that setting.
    static std::unique_ptr<Correction> make(const Adjustments::LensProfileChoice &choice, QSize size);
    ~Correction();
    Correction(const Correction &) = delete;
    Correction &operator=(const Correction &) = delete;
    // Whether distortion or lateral chromatic aberration move pixels, and whether vignetting is
    // corrected.
    bool movesPixels() const { return m_moves; }
    bool correctsVignetting() const { return m_vignetting; }
    // Where the corrected image's point (x, y) takes its red, green, and blue from in the photo, as
    // x, y pairs. The point itself when nothing moves.
    std::array<float, 6> sources(double x, double y) const;
    // The gain in linear light that corrects the falloff at the photo's point (x, y); 1 without it.
    double gain(double x, double y) const;

private:
    struct Data;
    explicit Correction(std::unique_ptr<Data> data);
    std::unique_ptr<Data> m_data;
    bool m_moves = false;
    bool m_vignetting = false;
};

}  // namespace lensprofile
