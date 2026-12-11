#pragma once

#include <QImage>
#include <QString>

// A text watermark on an export (issue #10, slice 7): white text with a soft dark shadow, in a corner
// or the center, sized from the image's shorter side.
struct Watermark {
    enum Position { BottomRight = 0, BottomLeft = 1, TopRight = 2, TopLeft = 3, Center = 4 };
    static constexpr int maximumTextLength = 100;
    static constexpr int minimumSize = 1, maximumSize = 20;
    static constexpr int minimumOpacity = 10, maximumOpacity = 100;

    // Empty draws nothing.
    QString text;
    int position = BottomRight;
    // The text's height as a percentage of the shorter side.
    int size = 4;
    // Percent.
    int opacity = 60;

    bool isValid() const;
    bool operator==(const Watermark &other) const {
        return text == other.text && position == other.position && size == other.size && opacity == other.opacity;
    }
};

// Up to 100 characters (code points) without control, line-separator, or bidirectional override and
// isolate characters; empty is valid and means none.
bool isValidWatermarkText(const QString &text);

// image with watermark drawn, as 8-bit (A)RGB32 with alpha only if it had one; pixels the text doesn't
// touch keep their exact values. Without text it returns image
// unchanged. Drawing text needs a QGuiApplication (for the fonts); without one, or for an invalid
// watermark, it returns a null image. Safe on a worker thread.
QImage applyWatermark(const QImage &image, const Watermark &watermark);
