#pragma once

#include "catalog.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>

// What import found beside a photo's original. Only read: import never writes, renames, or touches a
// sidecar or an original.
struct SidecarImport {
    enum State { None, Read, Unreadable };
    State state = None;
    // The file name of the sidecar used, for example "IMG_0001.xmp". Empty when none was found.
    QString name;
    // Why the sidecar couldn't be read, when Unreadable.
    QString error;
    // Both "IMG_0001.xmp" and "IMG_0001.CR2.xmp" exist with different bytes; the first was used.
    bool differing = false;
    // The catalog metadata the sidecar seeds, set when Read: its fields and keywords (nested ones from
    // lr:hierarchicalSubject at their paths, and the plain ones that aren't a part of those), a capture
    // time override when the sidecar's date differs from the file's, and, when the stamp is
    // recorded, the sidecar's hash, size, and modification time.
    PhotoMetadata metadata;
    // The sidecar's star rating, 1 to 5, or 0 (unrated) for any other or none. Only a new import takes
    // it: "Load from sidecar" leaves the photo's rating as it is (issue #233).
    int rating = 0;
};

// Finds and reads the sidecar beside each photo of one import. Folder listings are kept for the
// finder's lifetime, so a folder of many photos is listed once. Safe on a worker; not shared.
class SidecarFinder {
public:
    // The sidecar names to try beside photoPath, in order: "<basename>.xmp", then
    // "<name.ext>.xmp" (darktable's form), each only when an entry with exactly that name, in that
    // case, is in the folder's listing. ".XMP" and other case variants are ignored, so the file
    // read is the one Photo Lab would write.
    QStringList candidates(const QString &photoPath);

    // Reads the first candidate beside photoPath and seeds catalog metadata from it. A symlink or
    // other non-regular file is refused as Unreadable, never followed. sourceCapturedAt is the
    // file's own capture time, so a sidecar date only becomes an override when it differs.
    // recordStamp is false when the photo was copied: the sidecar then isn't beside the cataloged
    // file, so its hash isn't recorded.
    SidecarImport read(const QString &photoPath, const QString &sourceCapturedAt, bool recordStamp);

private:
    QHash<QString, QSet<QString>> m_listings;
};
