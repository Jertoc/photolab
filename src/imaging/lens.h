#pragma once

#include "adjustments.h"
#include "lensprofile.h"

#include <QImage>
#include <array>
#include <memory>

// Manual lens corrections (issue #18, slice 1): distortion, lateral chromatic aberration (the red/cyan
// and blue/yellow fringes), and light falloff, measured on the whole unturned photo about its center
// in units of its half diagonal, so a preview and an export of any size agree. They run in one pass
// before the tone, so the tone works on the corrected light, and before the quarter turns, flips, and
// straighten, with which they commute: every correction is symmetric about the center.
// A Lensfun profile (slice 3, lensprofile.h) is corrected in the same pass, first: its vignetting in
// linear light and then the manual vignetting, and one resampling that takes each channel from where
// the manual mapping puts it in the profile-corrected photo. The manual controls stay overrides on top.
namespace lens {

// Where an output pixel at radius r (0 at the center, 1 at a corner) takes its light from, as a
// fraction of r, for one channel: the distortion's cubic, times the auto scale that keeps the frame
// filled, times the channel's fringe scale. 0 is red, 1 green, 2 blue. With a profile that moves
// pixels, apply replaces the scale with one that keeps the frame filled through both.
struct Mapping {
    double distortion = 0;         // a in r (1 - a r^2): positive corrects barrel, negative pincushion.
    double scale = 1;              // At most 1: what keeps every channel's corners inside the photo.
    std::array<double, 3> fringe{1, 1, 1};
    double sourceRadius(double r, int channel) const { return scale * fringe[channel] * r * (1 - distortion * r * r); }
};
Mapping mappingOf(const Adjustments &edits);

// The falloff correction's gain in linear light at radius r: 1 at the center and everywhere when
// Lens vignetting is 0.
double vignettingGain(const Adjustments &edits, double r);

// How a photo of one size is corrected: the manual controls and, when the database has it, the
// profile. Built once per image; its methods are safe to call from several threads at once.
class Geometry {
public:
    Geometry(const Adjustments &edits, QSize size);
    ~Geometry();
    Geometry(const Geometry &) = delete;
    Geometry &operator=(const Geometry &) = delete;
    bool movesPixels() const { return m_moves; }
    bool correctsVignetting() const { return m_vignetting; }
    // Whether the stored profile is in the database and corrects something at its setting.
    bool hasProfile() const { return m_profile != nullptr; }
    // The scale that keeps the frame filled, as in Mapping.
    double scale() const { return m_map.scale; }
    // Where the corrected pixel (x, y) takes its red, green, and blue from, as x, y pixel indices
    // (a pixel's center is a whole number) in the photo.
    std::array<double, 6> sources(int x, int y) const;
    // The falloff correction's gain in linear light for pixel (x, y), whose sources are from.
    double gain(int x, int y, const std::array<double, 6> &from) const;

private:
    Adjustments m_edits;
    QSize m_size;
    Mapping m_map;
    std::unique_ptr<lensprofile::Correction> m_profile;
    double m_cx = 0, m_cy = 0, m_half = 1;
    bool m_moves = false, m_vignetting = false, m_profileMoves = false, m_profileFalloff = false, m_sameFringes = true;
};

// The manual controls only: whether any is set, and whether distortion or a fringe moves pixels.
bool hasCorrections(const Adjustments &edits);
bool movesPixels(const Adjustments &edits);

// image corrected in place, by the profile when the database has it (it is left out otherwise) and
// the manual controls. A format other than 8-bit ARGB32 or RGB32 or 16-bit RGBA64 or RGBX64 is
// converted to ARGB32 or RGBA64 first.
void apply(QImage &image, const Adjustments &edits);

}  // namespace lens
