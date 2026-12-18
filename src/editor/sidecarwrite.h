#pragma once

#include "catalog.h"

#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

// Writing a photo's catalog metadata to its XMP sidecar, only when the user asks. The file is always
// "<dir>/<basename>.xmp" (Lightroom's and Capture One's name), so a RAW and a JPEG with the same
// basename share it; darktable's "<name.ext>.xmp" is never written. Nothing is ever written into
// an original.

// The sidecar Photo Lab writes for the photo at photoPath: "IMG_0001.xmp" for "IMG_0001.CR2".
QString sidecarPathFor(const QString &photoPath);

struct SidecarWrite {
    enum Status {
        // The sidecar now holds the metadata; the stamp below describes the new file.
        Written,
        // The sidecar isn't the one Photo Lab last read or wrote, so nothing was written. sha256 is
        // the hash of the file found, which an explicit overwrite must still match.
        Conflict,
        // No bytes staged. A retry must match both sha256 and otherLanguages.
        OtherLanguages,
        // Never written: reason is "symlink", "notRegular", "original", "malformed", "cantMergeSafely", "tooLarge", or
        // "readOnlyFile" (an existing sidecar the user can't write).
        Refused,
        // An error while writing; reason holds the message. Nothing was replaced.
        Failed,
    };
    Status status = Failed;
    QString reason;
    QStringList otherLanguages;
    // The sidecar's file name, for example "IMG_0001.xmp".
    QString name;
    QString sha256;
    std::optional<qint64> size, mtimeNs;
};

// Writes metadata into the sidecar beside photoPath. expectedSha256 is the hash of the sidecar as
// Photo Lab last read or wrote it, or empty when it knows none.
//
// When no sidecar exists, a new one is created, and never replaces a file that appears meanwhile.
// When one exists, it is refused if it is a symlink, not a regular file, the original itself (a hard
// link), larger than the read limit, not writable by the user, or not well-formed XMP; and it is a conflict, with nothing
// written, unless its bytes hash to expectedSha256. Otherwise the metadata is merged into its XMP
// in memory, keeping every field Photo Lab doesn't manage, written to a temporary file in the same
// folder with the sidecar's mode and fsynced, and renamed over the sidecar only if the sidecar still
// hashes the same just before. Safe on any thread; blocks on the disk.
SidecarWrite writeSidecarFile(const QString &photoPath, const PhotoMetadata &metadata, const QString &expectedSha256,
                              const QStringList &approvedClears = {});

namespace sidecar_write_testing {
// Runs once the new file is staged and fsynced, just before the existing sidecar is hashed again
// for the swap (or before a new one is published), so a test can change the sidecar at the last
// moment. Empty restores normal behavior.
void setBeforeReplace(std::function<void()> hook);
}
