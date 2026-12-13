#pragma once

#include "imaging/adjustments.h"
#include "imaging/cubelut.h"

#include <QList>
#include <QString>

#include <memory>
#include <optional>

// The creative looks photos take (issue #144, slice 4): .cube tables copied into a store in Photo
// Lab's data folder and named by their contents' SHA-256, as camera profiles are (profilestore), so a
// photo keeps its look after the file it came from moves. A recipe names a look by that id
// (Adjustments::LookChoice).

// "<64 lowercase hex digits>.cube".
bool isLookId(const QString &id);
// The longest look name kept in a recipe.
inline constexpr int maximumLookName = 200;

// $XDG_DATA_HOME/photolab/looks (by default ~/.local/share/photolab/looks), shared by every catalog.
QString lookStorePath();

struct StoredLook {
    QString id;
    // The table's TITLE, else the name of the file it was first added from, without its suffix
    // (kept beside it as "<id>.name"); at most maximumLookName characters.
    QString name;
    int size = 0;  // Points a side
};

struct LookImport {
    CubeStatus status = CubeStatus::Unreadable;  // Read when it is in the store
    StoredLook look;
    bool failedToWrite = false;  // Read, but the store couldn't be written
};

// Reads the .cube file at source and copies it into store unless it is there already. Anything
// readCube doesn't read is refused with its status.
LookImport importLook(const QString &source, const QString &store = lookStorePath());

// The looks in store that read, by name (then id).
QList<StoredLook> storedLooks(const QString &store = lookStorePath());

// The look with id, read from store and checked against its id: Unreadable when it is missing or
// its contents changed.
CubeRead loadLook(const QString &id, const QString &store = lookStorePath());
// The stored look with id, described as storedLooks lists it; nothing when it is missing or changed.
std::optional<StoredLook> storedLook(const QString &id, const QString &store = lookStorePath());
// Takes the look with id out of the store, with the name it was added under (slice 5c): photos
// with it then find it missing, until the same file is added again. True when it is gone, or was
// never there; false for a name that isn't a look's, or a file that couldn't be removed.
bool removeLook(const QString &id, const QString &store = lookStorePath());

// What a photo with choice takes: nothing for no look, else the stored table, or missing when the
// store doesn't hold it as stored. A table is read once and kept while its file is unchanged (a few
// at a time); safe to call from any thread.
struct ChosenLook {
    std::shared_ptr<const CubeLut> lut;  // Null for no look, or when missing
    int amount = 0;
    bool missing = false;
};
ChosenLook chosenLook(const Adjustments::LookChoice &choice, const QString &store = lookStorePath());

// While one lives on a thread, chosenLook there doesn't read a table it hasn't cached: it gives no
// table, not missing, so a develop on the GUI thread shows the photo without the look for a moment
// rather than reading and hashing the file; skipped() says whether it did so.
class DeferLookReads {
public:
    DeferLookReads();
    ~DeferLookReads();
    DeferLookReads(const DeferLookReads &) = delete;
    DeferLookReads &operator=(const DeferLookReads &) = delete;
    // Whether a read was put off while this lived: then the develop lacks the look, whatever the
    // cache holds by now, since another thread may have read it meanwhile.
    bool skipped() const { return m_skipped; }

private:
    DeferLookReads *m_previous;
    bool m_skipped = false;
    friend ChosenLook chosenLook(const Adjustments::LookChoice &, const QString &);
};
// Whether chosenLook has the outcome for choice's file as it is now (read, or found changed), or
// there is nothing to read (no look, or no file): true when it wouldn't read. For checks only: a
// develop learns that it went without a look from DeferLookReads::skipped, which another thread
// reading the look meanwhile can't undo.
bool lookReady(const Adjustments::LookChoice &choice, const QString &store = lookStorePath());

// Whether choice names a look the store doesn't hold: no file, or one developing (chosenLook) found
// changed in place. Cheap enough for the GUI thread: it never reads the file.
bool lookFileMissing(const Adjustments::LookChoice &choice, const QString &store = lookStorePath());
