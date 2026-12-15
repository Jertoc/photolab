#pragma once

#include "adjustments.h"

#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>

// Fields of a recipe that copy and paste and presets choose between (issue #15). A field is a
// recipe key: each adjustment table key, then "curves", "sampledColors", "rotation", the geometry
// keys, "crop", and "cropAspect", which the Crop group copies with the crop, "cameraProfile" and
// "look" (issue #144), "lensProfile" (issue #18), which the Lens corrections group copies, and
// "masks" (issue #22), the Masks group, and "retouch" (issue #24), the Retouch group.
namespace editfields {

// Every field, in table order and then the others above.
QStringList all();

// The groups the paste dialog offers, in order. Each field is in exactly one group.
struct Group {
    const char *key;    // Stable, for remembering choices: "tone", "curves", ...
    const char *label;  // English, translated in the UI.
    QStringList fields;
    // Whether an edit preset can hold the group. A camera profile can't (issue #144): it belongs to
    // one camera, and an older Photo Lab refuses a presets file naming a group it doesn't know.
    bool inPresets = true;
};
const QList<Group> &groups();
// The fields of these group keys; unknown keys are ignored.
QSet<QString> fieldsOf(const QStringList &groupKeys);

// The crop cut to bounds, then, unless it already has the aspect (width to height) to the nearest
// pixel, the largest rectangle of the aspect centered in it. Fitting a fitted crop changes nothing.
// The crop itself for an empty aspect.
QRect fitAspect(const QRect &crop, QSize aspect, QSize bounds);

// The target with the masked fields taken from source; everything else is the target's own.
// Sizes are the photos' full-resolution sizes before rotation. A copied crop keeps its place as
// fractions of the source after rotation, scaled to the target after rotation; a copied rotation
// without the crop turns the target's own crop and locked aspect with the photo, as Rotate does.
Adjustments apply(const Adjustments &target, QSize targetSize, const Adjustments &source, QSize sourceSize,
                  const QSet<QString> &fields);

}  // namespace editfields
