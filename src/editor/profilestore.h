#pragma once

#include "imaging/adjustments.h"
#include "imaging/cameraprofile.h"

#include <QList>
#include <QString>

#include <memory>
#include <optional>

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

// The stored profile with id, described as storedCameraProfiles lists it; nothing when it is missing
// or changed.
std::optional<StoredCameraProfile> storedCameraProfile(const QString &id,
                                                       const QString &store = cameraProfileStorePath());
// Takes the profile with id out of the store, with the name it was added under (slice 5c): photos
// with it then find it missing, until the same file is added again. True when it is gone, or was
// never there; false for a name that isn't a profile's, or a file that couldn't be removed.
bool removeCameraProfile(const QString &id, const QString &store = cameraProfileStorePath());

// What a photo with choice develops through: nothing for the built-in camera color, else the stored
// profile, or missing when the store doesn't hold it as stored. A profile is read once and kept while
// its file is unchanged (a few at a time); safe to call from any thread.
struct ChosenCameraProfile {
    std::shared_ptr<const ProfileRead> profile;  // Null for the built-in color, or when missing
    bool missing = false;
    const ProfileRead *get() const { return profile.get(); }
};
ChosenCameraProfile chosenCameraProfile(const Adjustments::CameraProfileChoice &choice,
                                        const QString &store = cameraProfileStorePath());
// Whether the photo at path develops through a camera profile when one is chosen: a camera RAW.
bool takesCameraProfile(const QString &path);
// rawCameraModel, read once and kept while the file's size and time are unchanged; safe from any thread.
QString cachedCameraModel(const QString &path);
// The same without reading the file: nothing when the RAW's camera hasn't been read (the preview and
// thumbnail workers read it), so the GUI thread never waits on LibRaw.
std::optional<QString> knownCameraModel(const QString &path);
