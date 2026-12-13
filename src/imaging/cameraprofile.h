#pragma once

#include <QByteArray>
#include <QColorSpace>
#include <QList>
#include <QPointF>
#include <QString>
#include <array>
#include <optional>

// Camera profiles (issue #144, slice 1): reading a DNG camera profile (DCP) or an ICC profile, and
// the DNG specification's color math a DCP needs, with no photo or UI involved. Developing a RAW
// photo through a profile is a later slice.

using Vec3 = std::array<double, 3>;
using Matrix3 = std::array<double, 9>;  // Row by row

Vec3 multiply(const Matrix3 &m, const Vec3 &v);
Matrix3 multiply(const Matrix3 &a, const Matrix3 &b);
// Nothing for a matrix too near singular to invert.
std::optional<Matrix3> inverted(const Matrix3 &m);

// A table of adjustments by hue, saturation, and value, as ProfileHueSatMapData and
// ProfileLookTableData hold it: for each entry, a hue shift in degrees, a saturation scale, and a
// value scale, stored value by value, then hue by hue, with saturation varying fastest.
struct HueSatMap {
    int hues = 0;
    int saturations = 0;
    int values = 0;
    // Values are looked up through the sRGB curve (encoding 1) rather than linearly (encoding 0).
    bool srgbValues = false;
    QList<float> entries;

    bool isEmpty() const { return entries.isEmpty(); }
    bool sameShape(const HueSatMap &other) const {
        return hues == other.hues && saturations == other.saturations && values == other.values;
    }
};

// What a DCP holds that developing uses. Matrices are 3 x 3: Photo Lab reads three-color profiles only.
struct CameraProfile {
    QString name;         // ProfileName
    QString cameraModel;  // UniqueCameraModel, which the profile was made for
    QString copyright;    // ProfileCopyright
    int illuminant1 = 0;  // CalibrationIlluminant1, as an EXIF LightSource
    int illuminant2 = 0;  // 0 when the profile has one illuminant
    Matrix3 colorMatrix1{};  // XYZ to camera under illuminant1
    std::optional<Matrix3> colorMatrix2;
    std::optional<Matrix3> forwardMatrix1;  // White-balanced camera to XYZ D50
    std::optional<Matrix3> forwardMatrix2;
    HueSatMap hueSatMap1;
    HueSatMap hueSatMap2;
    HueSatMap lookTable;
    QList<QPointF> toneCurve;  // 0..1 to 0..1, x increasing; empty for none
    double baselineExposureOffset = 0;

    bool dualIlluminant() const { return colorMatrix2.has_value() && illuminant2 != 0; }
};

enum class ProfileStatus {
    Read,
    Unreadable,   // The file couldn't be opened or is too large.
    NotProfile,   // Neither a DCP nor an ICC profile.
    Malformed,    // A DCP or ICC profile whose contents are broken or out of range.
    Unsupported,  // A valid profile Photo Lab can't develop with: four colors, a third illuminant or one
                  // given by its chromaticity (DNG 1.6), or ICC that isn't RGB.
};

enum class ProfileKind { Dcp, Icc };

struct ProfileRead {
    ProfileStatus status = ProfileStatus::Unreadable;
    ProfileKind kind = ProfileKind::Dcp;
    CameraProfile camera;  // A DCP's contents
    QColorSpace icc;       // An ICC profile's color space
};

// The largest profile file read, in bytes.
inline constexpr qint64 maximumProfileBytes = 32 * 1024 * 1024;

ProfileRead readProfile(const QByteArray &bytes);
ProfileRead readProfileFile(const QString &path);

// The correlated color temperature, in kelvin, of an EXIF LightSource, as the DNG SDK assigns them
// (a fluorescent range's middle); 0 for an unknown or "other" source.
double illuminantTemperature(int lightSource);
// The correlated color temperature of a chromaticity (McCamy's approximation), within 2000 to 50000 K.
double temperatureFromXy(double x, double y);
// How much of the first illuminant's matrices and map to use at temperature: 1 at or beyond the
// first illuminant's temperature, 0 at or beyond the second's, and between, linear in inverse
// temperature. 1 for a profile with one illuminant.
double illuminantWeight(const CameraProfile &profile, double temperature);

// The matrix from camera RGB to XYZ D50 for a photo whose camera neutral (the camera's response to
// white, as AsShotNeutral) is cameraNeutral, following the DNG specification's "Mapping Camera
// Color Space to CIE XYZ Space": the illuminant is found iteratively from the neutral, the matrices
// are interpolated for it, and a forward matrix is used when present, otherwise the inverted color
// matrix with a Bradford adaptation to D50; forward matrices are first scaled to map white to D50.
// As in the DNG SDK, the neutral is scaled to a largest channel of 1, and that maps to D50 white with
// Y = 1. temperature, when given, receives the illuminant found. Nothing for matrices that can't be
// inverted or a neutral that isn't positive and finite.
std::optional<Matrix3> cameraToXyzD50(const CameraProfile &profile, const Vec3 &cameraNeutral,
                                      double *temperature = nullptr);
// The two maps blended at weight (as illuminantWeight gives it); the first when the second is empty
// or a different shape.
HueSatMap blendHueSatMaps(const HueSatMap &first, const HueSatMap &second, double weight);
// A linear ProPhoto RGB pixel through a hue, saturation, and value map, interpolated between
// entries and wrapping around in hue. Saturation is capped at 1. A pixel that isn't finite is
// returned as it is.
Vec3 applyHueSatMap(const HueSatMap &map, const Vec3 &rgb);
// The profile's tone curve at x in 0..1: a monotone cubic through its points, so it never
// overshoots; x itself when there is no curve or x is NaN.
double applyProfileToneCurve(const QList<QPointF> &curve, double x);

// The profile's tone curve applied to an RGB pixel as the DNG SDK does (RefBaselineRGBTone): the
// largest and smallest channels go through the curve and the middle one keeps its place between
// them, so hue is kept.
Vec3 applyProfileRgbTone(const QList<QPointF> &curve, const Vec3 &rgb);

// Linear ProPhoto RGB (ROMM, D50) from XYZ D50, the space the DNG SDK applies maps and curves in.
const Matrix3 &xyzD50ToProPhoto();

// A DCP prepared for one photo (issue #144, slice 2): from white-balanced linear camera RGB, as
// LibRaw outputs it with output_color 0, to linear ProPhoto RGB. whiteBalance holds the multipliers
// the camera RGB was balanced with (LibRaw's pre_mul), so the camera neutral is their inverse; a
// balanced white of 1 comes out with Y = 1. Then, kept within 0 to 1 as the DNG SDK pins it, the hue
// and saturation map (blended for the illuminant), the look table, and the tone curve, in the SDK's
// order. The exposure ramp the SDK applies between the maps (BaselineExposure and its profile
// offset) is not applied.
class ProfileTransform {
public:
    static std::optional<ProfileTransform> prepare(const CameraProfile &profile, const Vec3 &whiteBalance);
    Vec3 operator()(const Vec3 &balancedCamera) const;
    const Matrix3 &cameraToProPhoto() const { return m_cameraToProPhoto; }
    double temperature() const { return m_temperature; }

private:
    Matrix3 m_cameraToProPhoto{};
    HueSatMap m_hueSatMap;
    HueSatMap m_lookTable;
    QList<QPointF> m_toneCurve;
    double m_temperature = 0;
};

// The Bradford adaptation from one white to another, both given as XYZ and taken at Y = 1 (their
// chromaticities), so it maps fromWhite at Y = 1 to toWhite at Y = 1. As the DNG SDK's
// MapWhiteMatrix, negative cone responses count as 0 and each cone's ratio is kept within 0.1 to 10.
Matrix3 bradfordAdaptation(const Vec3 &fromWhite, const Vec3 &toWhite);
// D50 white as XYZ with Y = 1, as the ICC profile connection space uses it.
inline constexpr Vec3 d50White{0.9642, 1.0, 0.8249};
