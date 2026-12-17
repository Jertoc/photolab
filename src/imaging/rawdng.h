#pragma once

#include "adjustments.h"

#include <QByteArray>
#include <QSize>
#include <QString>

// Exports a camera RAW photo as a DNG that keeps its sensor data (issue #131): the Bayer mosaic as
// LibRaw unpacks it, its black and white levels, color matrix, and as-shot white balance, so a RAW
// editor can develop it again. Only the rotation and crop are applied, as the DNG's orientation and
// default crop; the other adjustments are recorded in its XMP for reference, under the photolab
// namespace, and a DNG reader ignores them. No pixel is rendered, resized, or converted.
enum class RawDngStatus {
    Written,
    NotRaw,    // The source isn't a camera RAW file LibRaw unpacks.
    NotBayer,  // Not a plain 2 x 2 Bayer RGB mosaic LibRaw finishes unpacking (X-Trans, four colors,
               // linear, Foveon, sRAW, Phase One's late black correction, an unusual black pattern).
    Failed,    // Unreadable, a crop outside the photo, or the destination couldn't be written.
};

struct RawDngResult {
    RawDngStatus status = RawDngStatus::Failed;
    QSize size;        // What a DNG reader shows: the crop, after the orientation.
    QByteArray bytes;  // The DNG, from encodeRawDng when Written.
};

// The namespace of the recorded adjustments in the DNG's XMP.
inline constexpr char rawDngXmpNamespace[] = "https://photolab.invalid/ns/edits/1.0/";
// Camera Raw's settings namespace, where the DNG's XMP also records calibration (issue #237) under
// Camera Raw's names for its Calibration panel.
inline constexpr char cameraRawXmpNamespace[] = "http://ns.adobe.com/camera-raw-settings/1.0/";
inline constexpr std::array<std::pair<Adjustments::Control, const char *>, 7> cameraRawCalibration{{
    {Adjustments::ShadowTint, "ShadowTint"},
    {Adjustments::RedPrimaryHue, "RedHue"},
    {Adjustments::RedPrimarySaturation, "RedSaturation"},
    {Adjustments::GreenPrimaryHue, "GreenHue"},
    {Adjustments::GreenPrimarySaturation, "GreenSaturation"},
    {Adjustments::BluePrimaryHue, "BlueHue"},
    {Adjustments::BluePrimarySaturation, "BlueSaturation"},
}};

// The DNG for source in memory (bytes), written nowhere.
// photoSize is the photo's size as Photo Lab reads it (readPhoto, before the rotation), which
// edits.crop is measured against; a source that develops to another size (a non-square pixel
// aspect or a rotated Fuji layout) is refused as NotBayer. path is never replaced unless replace.
RawDngResult encodeRawDng(const QString &source, const Adjustments &edits, QSize photoSize);
// encodeRawDng, then the bytes written to path (never replacing it unless replace); bytes is left empty.
RawDngResult writeRawDng(const QString &source, const QString &path, const Adjustments &edits, QSize photoSize,
                         bool replace);

// Whether two DNGs hold the same image data in their first directory (size, layout, and every
// sample), as a check that adding metadata left the sensor data alone.
bool sameRawDngData(const QByteArray &first, const QByteArray &second);
