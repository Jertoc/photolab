#include "watermark.h"

#include <QColorSpace>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <algorithm>
#include <cmath>

bool isValidWatermarkText(const QString &text) {
    if (text.size() > Watermark::maximumTextLength)
        return false;
    return std::none_of(text.cbegin(), text.cend(), [](QChar c) {
        const auto category = c.category();
        return category == QChar::Other_Control || category == QChar::Separator_Line ||
               category == QChar::Separator_Paragraph;
    });
}

bool Watermark::isValid() const {
    return isValidWatermarkText(text) && position >= BottomRight && position <= Center && size >= minimumSize &&
           size <= maximumSize && opacity >= minimumOpacity && opacity <= maximumOpacity;
}

QImage applyWatermark(const QImage &image, const Watermark &watermark) {
    if (!watermark.isValid())
        return {};
    const QString text = watermark.text.trimmed();
    if (text.isEmpty() || image.isNull())
        return image;
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        return {};
    const bool alpha = image.hasAlphaChannel();
    QImage canvas = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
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
    {
        QPainter painter(&canvas);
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
    QImage result = canvas.convertToFormat(alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    result.setColorSpace(image.colorSpace());
    result.setDotsPerMeterX(image.dotsPerMeterX());
    result.setDotsPerMeterY(image.dotsPerMeterY());
    return result;
}
