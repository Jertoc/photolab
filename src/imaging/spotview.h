#pragma once

#include <QImage>

// Visualize spots (issue #24, slice 2): a high-pass view of a photo that makes sensor dust and other
// small specks stand out. Display only; nothing here is stored or exported.
//
// Each pixel's luminance is compared with the mean of the square around it (a box of side
// 2 * spotViewRadius(size) + 1, edges extended), and how far it is from that mean, in levels, decides
// its gray: mid-gray (128) up to the threshold, then brighter by spotViewGain per level past it, to
// white. A smooth area, a gradient included, stays mid-gray; edges, texture, and specks show light
// or white. A higher threshold shows only stronger edges, so each pixel's gray never rises with it.
// Alpha is kept, so a transparent pixel stays transparent.
namespace spotview {

// The threshold, as the slider sets it, from 0 to 100, and in levels at its maximum.
inline constexpr int MaxThreshold = 100;
inline constexpr int DefaultThreshold = 50;
inline constexpr double MaxThresholdLevels = 25;
inline constexpr double Gain = 6;

// The box's half side for an image of size: 1/128 of its long edge, at least 2, so the fitted
// preview and the 1:1 view show the same features, and a speck up to that size shows whole.
int radius(QSize size);

// The view of image (any format) at threshold (clamped to 0..MaxThreshold), ARGB32.
QImage visualize(const QImage &image, int threshold);

}  // namespace spotview
