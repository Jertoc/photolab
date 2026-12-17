#pragma once

#include "adjustments.h"

#include <QImage>
#include <array>

// Calibration (issue #237): Shadows tint and the hue and saturation of the working space's red,
// green, and blue primaries, on linear working-space RGB after the camera profile and look have
// made it, before the tone (maintainer decision: the working space's primaries, not camera RGB).
//
// The primaries' controls are one 3 x 3 matrix whose rows sum to 1, so a neutral (R = G = B) stays
// exactly neutral. Each primary's image is chosen first: Hue mixes it toward its neighbour, by up to
// primaryHueMix of that primary at +-100 (positive red toward green, green toward blue, blue toward
// red, so red turns orange, green cyan, and blue purple; negative the other way), and Saturation
// scales its distance from its own mean by 1 +- primarySaturation. Each column is then scaled so
// white maps to white, as a DNG's color matrix is normalized to its white: a primary keeps its new
// chromaticity, and the others theirs, only changing brightness. Every column scale stays above 0.3
// across every combination of the six controls, so the matrix never collapses.
//
// Shadows tint then multiplies green against red and blue, keeping the luminance, weighted toward the
// shadows by (1 - t)^2, t the pixel's encoded luminance: up to shadowTintStops of green at black,
// positive toward magenta as in Lightroom. It tints neutral shadows on purpose.
namespace calibration {

constexpr double primaryHueMix = 0.2;
constexpr double primarySaturation = 0.3;
constexpr double shadowTintStops = 0.5;

// Whether any calibration control is set; with none, apply leaves the image exactly as it was.
bool active(const Adjustments &edits);
// The primaries' matrix, row by row, for linear RGB: out = M in. The identity with their controls at 0.
std::array<double, 9> primariesMatrix(const Adjustments &edits);
// The calibration of one linear RGB color, as apply does it before encoding.
std::array<double, 3> calibrateLinear(std::array<double, 3> rgb, const Adjustments &edits);
// Calibrates an 8-bit (Pixels8::format) or 16-bit (Pixels16 formats) image in place, its channels
// read with sRGB's curve, which every working space shares; alpha is kept. Nothing when !active.
void apply(QImage &image, const Adjustments &edits);

}  // namespace calibration
