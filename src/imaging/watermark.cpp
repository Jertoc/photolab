#include "watermark.h"

#include "pixels.h"

#include <QColorSpace>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <algorithm>
#include <cmath>

bool isValidWatermarkText(const QString &text) {
    // By code point, so an emoji's surrogate pair counts once and a lone surrogate is refused. Controls,
    // line and paragraph separators, and bidirectional overrides and isolates would break the line or
    // disguise what is drawn; the marks Arabic needs (ZWJ, ZWNJ) are fine.
    int count = 0;
    for (qsizetype i = 0; i < text.size(); ++i, ++count) {
        char32_t c = text[i].unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
            c = QChar::surrogateToUcs4(text[i], text[i + 1]);
            ++i;
        }
        const auto category = QChar::category(c);
        if (category == QChar::Other_Control || category == QChar::Other_Surrogate ||
            category == QChar::Separator_Line || category == QChar::Separator_Paragraph ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069) || c == 0xfffe || c == 0xffff)
            return false;
    }
    return count <= Watermark::maximumTextLength;
}

bool Watermark::isValid() const {
    return isValidWatermarkText(text) && position >= BottomRight && position <= Center && size >= minimumSize &&
           size <= maximumSize && opacity >= minimumOpacity && opacity <= maximumOpacity;
}

namespace {
// Source over, with the layer premultiplied and the photo not, only where the layer has ink, so a pixel
// the text doesn't touch keeps its exact value, alpha or not.
template <typename P>
void compositeInk(QImage &canvas, const QImage &layer, bool alpha) {
    for (int y = 0; y < canvas.height(); ++y) {
        const auto *ink = reinterpret_cast<const QRgb *>(layer.constScanLine(y));
        auto *out = reinterpret_cast<typename P::Pixel *>(canvas.scanLine(y));
        for (int x = 0; x < canvas.width(); ++x) {
            const int inkAlpha = qAlpha(ink[x]);
            if (inkAlpha == 0)
                continue;
            const double sa = inkAlpha / 255.0, da = alpha ? P::alpha(out[x]) / double(P::max) : 1.0;
            const double resultAlpha = sa + da * (1 - sa);
            const auto channel = [&](int inkValue, int photoValue) {
                const double premultiplied = inkValue / 255.0 + photoValue / double(P::max) * da * (1 - sa);
                return std::clamp(int(std::lround(premultiplied / resultAlpha * P::max)), 0, P::max);
            };
            out[x] = P::make(channel(qRed(ink[x]), P::red(out[x])), channel(qGreen(ink[x]), P::green(out[x])),
                             channel(qBlue(ink[x]), P::blue(out[x])),
                             alpha ? std::clamp(int(std::lround(resultAlpha * P::max)), 0, P::max) : P::max);
        }
    }
}
} // namespace

QImage applyWatermark(const QImage &image, const Watermark &watermark) {
    if (!watermark.isValid())
        return {};
    const QString text = watermark.text.trimmed();
    if (text.isEmpty() || image.isNull())
        return image;
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        return {};
    const bool alpha = image.hasAlphaChannel();
    // A 16-bit photo stays 16-bit (issue #12); the ink is drawn at 8 bits either way.
    const bool high = isHighBitDepth(image);
    QImage canvas = high ? image.convertToFormat(alpha ? Pixels16::format : Pixels16::opaqueFormat)
                         : image.convertToFormat(alpha ? Pixels8::format : Pixels8::opaqueFormat);
    const int shorter = std::min(canvas.width(), canvas.height());
    const double margin = std::max(1.0, shorter * 0.03);
    QFont font;
    font.setStyleHint(QFont::SansSerif);
    font.setFamily(QStringLiteral("sans-serif"));
    font.setPixelSize(std::max(1, int(std::lround(shorter * watermark.size / 100.0))));
    // Text too wide for the image between its margins shrinks to fit.
    const double room = std::max(1.0, canvas.width() - 2 * margin);
    for (int attempt = 0; attempt < 8; ++attempt) {
        const double width = QFontMetricsF(font).horizontalAdvance(text);
        if (width <= room || font.pixelSize() <= 1)
            break;
        font.setPixelSize(std::max(1, int(std::floor(font.pixelSize() * room / width))));
    }
    const QFontMetricsF metrics(font);
    const QSizeF box(std::min(room, metrics.horizontalAdvance(text)), metrics.height());
    const bool left = watermark.position == Watermark::BottomLeft || watermark.position == Watermark::TopLeft;
    const bool top = watermark.position == Watermark::TopLeft || watermark.position == Watermark::TopRight;
    QPointF corner;
    if (watermark.position == Watermark::Center)
        corner = QPointF((canvas.width() - box.width()) / 2, (canvas.height() - box.height()) / 2);
    else
        corner = QPointF(left ? margin : canvas.width() - margin - box.width(),
                         top ? margin : canvas.height() - margin - box.height());
    const QRectF area(corner, box);
    // Drawn on a transparent layer, then composited only where the layer has ink, so a pixel the text
    // doesn't touch keeps its exact value, alpha or not.
    QImage layer(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    layer.fill(Qt::transparent);
    {
        QPainter painter(&layer);
        painter.setRenderHint(QPainter::TextAntialiasing);
        painter.setFont(font);
        // A soft shadow below and right, so the white text reads on light photos too.
        const double offset = std::max(1.0, font.pixelSize() / 16.0);
        painter.setOpacity(watermark.opacity / 100.0 * 0.5);
        painter.setPen(Qt::black);
        painter.drawText(area.translated(offset, offset), Qt::AlignCenter | Qt::TextSingleLine, text);
        painter.setOpacity(watermark.opacity / 100.0);
        painter.setPen(Qt::white);
        painter.drawText(area, Qt::AlignCenter | Qt::TextSingleLine, text);
    }
    if (high)
        compositeInk<Pixels16>(canvas, layer, alpha);
    else
        compositeInk<Pixels8>(canvas, layer, alpha);
    canvas.setColorSpace(image.colorSpace());
    canvas.setDotsPerMeterX(image.dotsPerMeterX());
    canvas.setDotsPerMeterY(image.dotsPerMeterY());
    return canvas;
}
