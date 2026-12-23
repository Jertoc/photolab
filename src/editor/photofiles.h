#pragma once

#include "catalog.h"
#include "photolibrary.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <functional>
#include <optional>

class CatalogSession;
class CollectionsController;
struct statx;

// File helpers for removing, deleting, and renaming photos and folders (issue #232). None of them
// ever deletes a file or replaces one.
// The sidecar that goes with an original is the one Photo Lab writes, sidecarPathFor's
// "<dir>/<basename>.xmp".
namespace photofiles {
// Whether name can name a file or folder in a folder: not empty, "." or "..", without "/" or control
// characters, at most 255 bytes in UTF-8, and without spaces at either end.
bool isValidName(const QString &name);
// Whether anything is at path, a dangling symlink included.
bool pathTaken(const QString &path);
// Whether a regular file (not a symlink) is at path.
bool isRegularFile(const QString &path);
// Whether a folder (not a symlink to one) is at path.
bool isFolder(const QString &path);
// Renames from to to, never replacing anything at to: an atomic no-replace rename, or for a file on a
// filesystem without one, a hard link and unlinking the old name. On failure *error holds the errno.
bool moveWithoutReplacing(const QString &from, const QString &to, int *error = nullptr);

// A file moved to the desktop trash: where it was, where the trash holds it, and what tells that file
// from another one that takes its name there later (issue #298).
struct Trashed {
    QString path;
    // Empty when the trash didn't say.
    QString trashPath;
    // Its creation time and inode number, or, where the filesystem has no creation time or no lasting inode
    // number, also its size and modification time. Read once it was in the trash. Empty when it couldn't be
    // read, or wasn't that of the file that went.
    QByteArray identity;
    // The bytes of its .trashinfo, which name the path it came from and when it went, or empty when it couldn't
    // be read.
    QByteArray info;
    // The folder it left, behind any link: its device, inode number, and creation time. Empty when it couldn't be
    // read.
    QByteArray folder;
    bool operator==(const Trashed &other) const { return path == other.path && trashPath == other.trashPath; }
};
// Moves the file at path into the desktop trash, as the freedesktop.org trash specification sets out
// (QFile::moveToTrash: the home trash in $XDG_DATA_HOME/Trash, or a .Trash-$uid at the top of another
// filesystem, with an info/*.trashinfo naming the path). Never deletes it: when no trash on its
// filesystem takes it, it stays and an error is returned. A file that did go is always returned; *error is
// then set too when another file already has its name, that can't be read, or the trash didn't say where it
// went. stamp is the file's fileStamp from before, which tells the original from another file: when it stayed,
// and in the trash, as the record gets no identity when the trash holds another file by then. Without it, any
// file at path after the move counts as another. *extraEntry tells whether an original that stayed is in the
// trash too.
std::optional<Trashed> moveToTrash(const QString &path, QString *error, const QString &stamp = {},
                                   bool *extraEntry = nullptr);
// What tells the file with this status, on a filesystem of this type (statfs f_type), from any other that takes
// its name: empty for anything but a regular file, and nullopt when the status lacks a field that is needed.
std::optional<QByteArray> identityOf(const struct statx &status, quint32 filesystem);
// What tells the file at path now from any other, and from itself once rewritten: its identity, size, and
// modification time. Empty when no regular file is there, and nullopt when its status can't be read.
std::optional<QString> fileStamp(const QString &path);
// The file the trash holds at trashPath now, which came from path.
Trashed trashedAt(const QString &path, const QString &trashPath);
// Why the file can't come back from the trash, or empty when the trash still holds it at file.trashPath, edited
// or not. *gone tells whether that is for good: the trash can be read and holds nothing or another file there.
// Otherwise it can't be told now, as with a folder that can't be read or a drive that isn't mounted.
QString trashedFileError(const Trashed &file, bool *gone = nullptr);
// Whether the file at file.path is the very file that went, rewritten or not: Qt links a file into the trash, and
// its first name stays when the folder can't change by then, or someone put it back (issue #298). Never while its
// folder is the trash's own, as through a link: the file is only in the trash then.
bool isBack(const Trashed &file);
// Why the file can't come back to its folder as it is now: it is the trash's own, or a link that doesn't lead to the
// folder the file left, or not for certain. Empty for any other; a real folder is never compared.
QString folderError(const Trashed &file);
// Whether the trash holds the file at path at trashPath too, as an entry of its own. It stays there, with its
// .trashinfo: removing a name by its path could take a file's last one, or another file's.
bool hasExtraEntry(const QString &path, const QString &trashPath);
// Puts a trashed file back at its path, only if it is still that file and never over anything there, then
// removes its .trashinfo, as restoring from the trash does. One that is back already needs nothing, and what the
// trash still has of it stays. Returns an error, having changed nothing, when it can't.
QString restoreFromTrash(const Trashed &file);
// The .trashinfo the trash keeps for a file it holds at trashPath.
QString trashInfoPath(const QString &trashPath);
// Removes the .trashinfo of a file that has left the trash, only if it can be read and is still that file's.
void removeTrashInfo(const Trashed &file);
}

// Removing photos from the catalog, moving them to the trash, renaming them, and creating, renaming,
// and moving folders (issue #232), with undo for remove and delete. Remove and its undo change the
// library and queue saves at once; the others are catalog transfers that move files on a worker and,
// for a rename, update the catalog there too, putting the files back if the catalog can't follow.
// Each refuses with a message and changes nothing when a check fails. Undo lasts for the session and
// is cleared when the catalog is replaced.
class PhotoFiles : public QObject {
    Q_OBJECT
public:
    struct Callbacks {
        // Whether photos may be removed or put back now (as for virtual copies).
        std::function<bool()> canEdit;
        // Before the library's rows change: ends a slider gesture and drops row-bound work.
        std::function<void()> rowsChanging;
        // A photo leaves the library: drops its thumbnail.
        std::function<void(const QString &key)> forgetPhoto;
    };

    PhotoFiles(PhotoLibrary &library, CatalogSession &catalog, CollectionsController &collections,
               Callbacks callbacks);

    // Removes the photos with keys from the catalog, each original with its virtual copies, never
    // touching a file. Like undo, only while no catalog save is waiting or running. Returns an empty
    // string, or why nothing was removed.
    QString remove(const QStringList &keys);
    // What moving the photos with keys to the trash would move: {error, names (the originals' file
    // names, with their folders where two are the same), sidecars (the sidecars' names likewise, without one
    // another photo that stays, cataloged or only on disk, shares)}. error is set, and
    // nothing would move, for a virtual copy, an original that still has virtual copies (maintainer decision
    // D1), one not at its path, a file whose status can't be read, or a sidecar whose folder can't be. The
    // plan also holds the keys, the paths, and the files' stamps, for moveToTrash.
    QVariantMap deletePlan(const QStringList &keys) const;
    // Moves exactly the files of a plan the user confirmed to the trash, then removes the photos from the
    // catalog. Returns an empty map when started. Otherwise nothing moves, and it returns the plan to ask
    // about next: the current one, with its error, or with a notice when it is no longer the confirmed one
    // (issue #298); or the confirmed one with a notice while the catalog is busy. When a move fails, the files
    // go back; a photo whose place another file took meanwhile, or may have, leaves the catalog, for undo to
    // bring back.
    QVariantMap moveToTrash(const QVariantMap &confirmed);
    // Renames the file of the photo with key, with its sidecar, keeping the extension. Refuses for one
    // whose sidecar another photo, cataloged or only on disk, shares, or while that can't be told.
    // Returns an empty string when started, or why not.
    QString rename(const QString &key, const QString &name);
    // Creates the folder name in parent, listed in the library's folders this session.
    QString createFolder(const QString &parent, const QString &name);
    // Renames folder, or moves it into parent, with everything in it, and every cataloged photo in it.
    QString renameFolder(const QString &folder, const QString &name);
    QString moveFolder(const QString &folder, const QString &parent);
    // The folders a folder can move into: the library's folders and the folders holding them, up to
    // but not including the root, without the folder, those inside it, and its own parent.
    QStringList folderTargets(const QString &folder) const;
    // Undoes the last remove or move to the trash. Returns an empty string when done or started, or why nothing
    // was put back. Photos whose files are gone from the trash for good leave the record then, so the next undo
    // brings back the rest.
    QString undo();
    // {kind: "remove", "delete", or "" when there is nothing to undo, count: photos it would bring back}.
    QVariantMap undoState() const;
    // Forgets what can be undone and the folders created, for a new catalog.
    void clear();

signals:
    // Photos were removed or put back; key is the photo to open, empty for none.
    void rowsChanged(const QString &key);
    // Photo paths changed: a rename or a folder moved. The library model has been rebuilt.
    void pathsChanged();
    void undoChanged();
    // A file operation run as a transfer ended: operation is "delete", "rename", "renameFolder",
    // "moveFolder", or "undoDelete", and error empty on success.
    void finished(const QString &operation, const QString &error);
    void statusChanged(int status);

private:
    struct Undo {
        enum Kind { Remove, Delete };
        Kind kind = Remove;
        // The photos, with their rows before they went, in ascending rows.
        QList<std::pair<int, PhotoLibrary::Photo>> photos;
        // The albums and stacks as they were before.
        QList<CatalogAlbum> albums;
        // The custom orders as they were before (issue #234); the catalog drops the photos' places.
        CatalogOrders orders;
        // For a delete: the files moved to the trash.
        QList<photofiles::Trashed> files;
    };
    // The photo to open once the photos at rows have gone: the open one if it stays, else the next
    // that stays, else the one before; empty when none stays.
    QString openAfter(const QList<int> &rows) const;
    // Takes the photos at rows out of the library and queues their removal; returns the undo record.
    Undo take(QList<int> rows);
    // Puts an undone record's photos back in the library and queues them.
    void putBack(const Undo &undo);
    // Why a photo at path can't be put back: another original in the library uses its path, or a copy's
    // original is gone.
    QString pathInCatalog(const Undo &undo) const;
    // Takes what can never come back out of the last record, and the record when nothing is left: the photos and
    // sidecars whose paths are in gone, and copies whose original neither the library nor a record has. Returns a
    // message that names them, or empty when there are none.
    QString dropGone(const QStringList &gone);
    // Whether any cataloged photo's path is path or lies inside it, compared as import compares paths.
    bool cataloged(const QString &path, const QString &except = {}) const;
    QString moveFolderTo(const QString &folder, const QString &target, const QString &operation, int status);
    // Changes recorded paths after a folder moved, or, with the id of its original, after a photo was renamed.
    void movePaths(const QString &from, const QString &to, const QString &original = {});
    QString busyMessage() const;

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    CollectionsController &m_collections;
    Callbacks m_callbacks;
    QList<Undo> m_undo;
};
