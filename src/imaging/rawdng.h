#pragma once

#include "adjustments.h"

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
    NotBayer,  // Its sensor isn't a plain 2 x 2 Bayer RGB mosaic (X-Trans, four colors, linear, Foveon).
    Failed,    // Unreadable, a crop outside the photo, or the destination couldn't be written.
};

struct RawDngResult {
    RawDngStatus status = RawDngStatus::Failed;
    QSize size;  // What a DNG reader shows: the crop, after the orientation.
};

// The namespace of the recorded adjustments in the DNG's XMP.
inline constexpr char rawDngXmpNamespace[] = "https://photolab.invalid/ns/edits/1.0/";

// photoSize is the photo's size as Photo Lab reads it (readPhoto, before the rotation), which
// edits.crop is measured against; a source that develops to another size (a non-square pixel
// aspect or a rotated Fuji layout) is refused as NotBayer. path is never replaced unless replace.
RawDngResult writeRawDng(const QString &source, const QString &path, const Adjustments &edits, QSize photoSize,
                         bool replace);
