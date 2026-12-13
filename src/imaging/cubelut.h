#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QString>
#include <array>

// Creative looks (issue #144, slice 4): a 3D lookup table in the .cube format (Adobe's Cube LUT
// specification 1.0, with Resolve's LUT_3D_INPUT_RANGE), applied to sRGB-encoded RGB before the
// adjustments, with an amount.

// The largest LUT_3D_SIZE read: 129 points a side is about 26 MiB of samples.
inline constexpr int maximumCubeSize = 129;
// The largest file read; a 129-point table in text is about 60 MiB.
inline constexpr qint64 maximumCubeBytes = 96 * 1024 * 1024;

struct CubeLut {
    QString title;
    int size = 0;  // Points a side
    std::array<float, 3> domainMin{0, 0, 0};
    std::array<float, 3> domainMax{1, 1, 1};
    // size³ entries of red, green, and blue, red varying fastest, then green, then blue.
    QList<float> values;
};

enum class CubeStatus {
    Read,
    Unreadable,   // Not read, or larger than maximumCubeBytes
    NotCube,      // No LUT_3D_SIZE or LUT_1D_SIZE: not a .cube file
    Malformed,    // A .cube file that breaks the format: a bad line, a value that isn't finite, the wrong count
    Unsupported,  // A 1D LUT, or a 3D one larger than maximumCubeSize
};

struct CubeRead {
    CubeStatus status = CubeStatus::Unreadable;
    CubeLut lut;
};

CubeRead readCube(const QByteArray &bytes);

// The table's color for encoded RGB in 0..1, through tetrahedral interpolation, the input clamped to
// the table's domain.
// lut must be as readCube reads it: at least 2 points a side, and all of them.
std::array<float, 3> sampleCube(const CubeLut &lut, std::array<float, 3> rgb);

// Applies lut to image's encoded RGB, mixed with the original by amount (0 to 100); alpha is kept.
// Takes 8-bit RGB32/ARGB32 and 16-bit RGBX64/RGBA64 images (straight alpha); others, premultiplied
// ones among them, are left alone and refused with false.
bool applyLook(QImage &image, const CubeLut &lut, int amount);
