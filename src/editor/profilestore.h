#pragma once

#include "imaging/cameraprofile.h"

#include <QList>
#include <QString>

// The camera profiles photos are developed through (issue #144), copied into a store in Photo Lab's
// data folder and named by their contents' SHA-256, so a photo keeps its profile after the file it
// came from moves, and the same profile added twice is stored once. A recipe names a profile by that
// id (Adjustments::CameraProfileChoice).

// "<64 lowercase hex digits>.dcp" or ".icc".
bool isCameraProfileId(const QString &id);
// The longest profile name kept in a recipe.
inline constexpr int maximumCameraProfileName = 200;

// $XDG_DATA_HOME/photolab/profiles (by default ~/.local/share/photolab/profiles), shared by every
// catalog, as edit presets are.
QString cameraProfileStorePath();

struct StoredCameraProfile {
    QString id;
    // The DCP's ProfileName or the ICC profile's description, else the name of the file it was
    // first added from, without its suffix (kept beside it as "<id>.name"); at most
    // maximumCameraProfileName characters.
    QString name;
    ProfileKind kind = ProfileKind::Dcp;
    QString cameraModel;  // A DCP's UniqueCameraModel; empty for ICC
};

struct CameraProfileImport {
    ProfileStatus status = ProfileStatus::Unreadable;  // Read when it is in the store
    StoredCameraProfile profile;
    bool failedToWrite = false;  // Read, but the store couldn't be written
};

// Reads the profile at source and copies it into store unless it is there already. Anything that
// isn't a profile Photo Lab can develop with is refused with readProfile's status.
CameraProfileImport importCameraProfile(const QString &source, const QString &store = cameraProfileStorePath());

// The profiles in store that read, by name (then id).
QList<StoredCameraProfile> storedCameraProfiles(const QString &store = cameraProfileStorePath());

// The profile with id, read from store and checked against its id: Unreadable when it is missing
// or its contents changed.
ProfileRead loadCameraProfile(const QString &id, const QString &store = cameraProfileStorePath());
