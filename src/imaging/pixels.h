#pragma once

#include <QImage>
#include <QRgba64>

// 8-bit (QRgb in ARGB32) and 16-bit (QRgba64 in RGBA64) pixels behind one interface, so the pixel code
// is written once and the 8-bit form does exactly what it did before 16-bit export (issue #12).
struct Pixels8 {
    using Pixel = QRgb;
    static constexpr int max = 255;
    // One level of this depth in 8-bit units.
    static constexpr double unit = 1.0;
    static constexpr QImage::Format format = QImage::Format_ARGB32;
    static constexpr QImage::Format opaqueFormat = QImage::Format_RGB32;
    static constexpr QImage::Format grayFormat = QImage::Format_Grayscale8;
    using Gray = uchar;
    static int red(Pixel p) { return qRed(p); }
    static int green(Pixel p) { return qGreen(p); }
    static int blue(Pixel p) { return qBlue(p); }
    static int alpha(Pixel p) { return qAlpha(p); }
    static int gray(Pixel p) { return qGray(p); }
    static Pixel make(int r, int g, int b, int a) { return qRgba(r, g, b, a); }
};

struct Pixels16 {
    using Pixel = QRgba64;
    static constexpr int max = 65535;
    static constexpr double unit = 257.0;
    static constexpr QImage::Format format = QImage::Format_RGBA64;
    static constexpr QImage::Format opaqueFormat = QImage::Format_RGBX64;
    static constexpr QImage::Format grayFormat = QImage::Format_Grayscale16;
    using Gray = quint16;
    static int red(Pixel p) { return p.red(); }
    static int green(Pixel p) { return p.green(); }
    static int blue(Pixel p) { return p.blue(); }
    static int alpha(Pixel p) { return p.alpha(); }
    // qGray's weights, at 16 bits.
    static int gray(Pixel p) { return (p.red() * 11 + p.green() * 16 + p.blue() * 5) / 32; }
    static Pixel make(int r, int g, int b, int a) { return qRgba64(quint16(r), quint16(g), quint16(b), quint16(a)); }
};

// Whether image holds 16 bits or more per channel.
inline bool isHighBitDepth(const QImage &image) {
    return !image.isNull() && image.depth() >= 64;
}
