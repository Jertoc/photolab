#include "photofiles.h"

#include "catalogsession.h"
#include "collections.h"
#include "importcopy.h"
#include "imaging/photo_io.h"
#include "sidecarwrite.h"

#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QScopeGuard>
#include <QSet>
#include <QtConcurrentRun>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <optional>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace photofiles {
bool isValidName(const QString &name) {
    return !name.isEmpty() && name != QStringLiteral(".") && name != QStringLiteral("..") &&
           !name.contains(QLatin1Char('/')) && name.trimmed() == name && name.toUtf8().size() <= 255 &&
           std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

bool pathTaken(const QString &path) {
    struct stat status {};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0;
}

namespace {
// Whether a file could take the name at path. Unknown when that can't be read now, as in a folder without
// permission; that never counts as free (issue #298).
enum class Name { Free, Taken, Unknown };
Name nameAt(const QString &path) {
    if (pathTaken(path))
        return Name::Taken;
    return errno == ENOENT || errno == ENOTDIR || errno == ENAMETOOLONG ? Name::Free : Name::Unknown;
}
// Why no file can come back to path, whose name is taken or unknown.
QString nameError(Name name, const QString &path) {
    const QFileInfo file(path);
    return name == Name::Taken
        ? QObject::tr("Another file now has the name “%1”, so it can't be put back.").arg(file.fileName())
        : QObject::tr("The folder “%1” can't be read now, so “%2” can't be put back. Try again when it can.")
              .arg(file.absolutePath(), file.fileName());
}
}

bool isRegularFile(const QString &path) {
    struct stat status {};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0 && S_ISREG(status.st_mode);
}

bool isFolder(const QString &path) {
    struct stat status {};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0 && S_ISDIR(status.st_mode);
}

bool moveWithoutReplacing(const QString &from, const QString &to, int *error) {
    int ignored = 0;
    if (!error)
        error = &ignored;
    *error = 0;
    const QByteArray source = QFile::encodeName(from);
    const QByteArray target = QFile::encodeName(to);
    if (::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0)
        return true;
    const int code = errno;
    // Without a no-replace rename, a file can still move by a hard link, which refuses a taken name;
    // a folder can't, so it doesn't move.
    if ((code != EINVAL && code != ENOSYS) || !isRegularFile(from)) {
        *error = code;
        return false;
    }
    if (::link(source.constData(), target.constData()) != 0) {
        *error = errno;
        return false;
    }
    // Both names now hold the file; if the old one can't go, the new one goes again, so nothing moved.
    if (::unlink(source.constData()) != 0) {
        *error = errno;
        ::unlink(target.constData());
        return false;
    }
    return true;
}

// The .trashinfo the trash holds for a file in its files folder: <trash>/info/<name>.trashinfo.
QString trashInfoPath(const QString &trashPath) {
    const QFileInfo trashed(trashPath);
    return QDir::cleanPath(trashed.absolutePath() + QStringLiteral("/../info/") + trashed.fileName() +
                           QStringLiteral(".trashinfo"));
}

namespace {
// FAT, exFAT, FUSE, and SMB filesystems can give a file a new inode number whenever they look it up again.
bool keepsInodes(quint32 filesystem) {
    return filesystem != 0x4d44 && filesystem != 0x2011bab0 && filesystem != 0x65735546 &&
           filesystem != 0xff534d42 && filesystem != 0xfe534d42;
}
}

// A creation time and an inode number that stays decide alone, so the user's own file is known after a change;
// without both, its size and modification time count too. The first character tells which of these it has.
std::optional<QByteArray> identityOf(const struct statx &status, quint32 filesystem) {
    const auto time = [](const statx_timestamp &stamp) {
        return QByteArray::number(qint64(stamp.tv_sec)) + '.' + QByteArray::number(stamp.tv_nsec);
    };
    // statx can succeed and still leave out a field; stx_mask names those it filled in.
    const auto has = [&status](quint32 fields) { return (status.stx_mask & fields) == fields; };
    if (!has(STATX_TYPE))
        return std::nullopt;
    if (!S_ISREG(status.stx_mode))
        return QByteArray();
    const bool stableInode = keepsInodes(filesystem);
    const bool created = has(STATX_BTIME);
    if ((stableInode && !has(STATX_INO)) || (!(stableInode && created) && !has(STATX_SIZE | STATX_MTIME)))
        return std::nullopt;
    const QByteArray stays = QByteArray::number(int(stableInode) + 2 * int(created)) + ' ' +
                             (stableInode ? QByteArray::number(quint64(status.stx_ino)) : QByteArray()) + ' ' +
                             (created ? time(status.stx_btime) : QByteArray());
    return stableInode && created
        ? stays : stays + ' ' + QByteArray::number(quint64(status.stx_size)) + ' ' + time(status.stx_mtime);
}

std::optional<QString> fileStamp(const QString &path) {
    // The file itself, so that its status and its filesystem are of one file; this needs no right to read it.
    const int file = ::open(QFile::encodeName(path).constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (file < 0)
        return errno == ENOENT || errno == ENOTDIR || errno == ENAMETOOLONG ? std::optional(QString()) : std::nullopt;
    const auto close = qScopeGuard([file] { ::close(file); });
    struct statx status {};
    struct statfs filesystem {};
    if (::statx(file, "", AT_EMPTY_PATH, STATX_BASIC_STATS | STATX_BTIME, &status) != 0 ||
        ::fstatfs(file, &filesystem) != 0)
        return std::nullopt;
    const auto identity = identityOf(status, quint32(filesystem.f_type));
    if (!identity)
        return std::nullopt;
    if (identity->isEmpty())
        return QString();
    if ((status.stx_mask & (STATX_SIZE | STATX_MTIME)) != (STATX_SIZE | STATX_MTIME))
        return std::nullopt;
    return QStringLiteral("%1 %2 %3.%4").arg(QString::fromLatin1(*identity)).arg(quint64(status.stx_size))
        .arg(qint64(status.stx_mtime.tv_sec)).arg(status.stx_mtime.tv_nsec);
}

namespace {
// What a trash folder holds under a name. Unknown when the folder or the file can't be read now, as on a
// drive that isn't mounted, or the filesystem leaves out what tells the file.
struct Slot {
    enum State { Unknown, Empty, Taken };
    State state = Unknown;
    // For Taken: the file's identity, or empty for anything but a regular file.
    QByteArray identity;
};
Slot trashSlot(const QString &trashPath) {
    const QFileInfo trashed(trashPath);
    const QByteArray name = QFile::encodeName(trashed.fileName());
    const int folder = ::open(QFile::encodeName(trashed.absolutePath()).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (folder < 0)
        return {};
    const auto close = qScopeGuard([folder] { ::close(folder); });
    struct statx status {};
    struct statfs filesystem {};
    if (::statx(folder, name.constData(), AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &status) != 0)
        return {errno == ENOENT ? Slot::Empty : Slot::Unknown, {}};
    if (::fstatfs(folder, &filesystem) != 0)
        return {};
    const auto identity = identityOf(status, quint32(filesystem.f_type));
    return identity ? Slot{Slot::Taken, *identity} : Slot{};
}

// The bytes of the .trashinfo for the file at trashPath, or empty when it can't be read.
QByteArray trashInfo(const QString &trashPath) {
    const QString path = trashInfoPath(trashPath);
    QFile file(path);
    return isRegularFile(path) && file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Whether a file's stamp starts with this identity, so it is that file, rewritten or not.
bool stampOf(const std::optional<QString> &stamp, const QByteArray &identity) {
    return stamp && !identity.isEmpty() && stamp->startsWith(QString::fromLatin1(identity) + QLatin1Char(' '));
}

// Whether the folder of path is the folder that holds trashPath, as once it became a link to that one. Not known,
// and so false, when either can't be read.
bool inTrashFolder(const QString &path, const QString &trashPath) {
    struct stat folder {}, trash {};
    return !trashPath.isEmpty() &&
           ::stat(QFile::encodeName(QFileInfo(path).absolutePath()).constData(), &folder) == 0 &&
           ::stat(QFile::encodeName(QFileInfo(trashPath).absolutePath()).constData(), &trash) == 0 &&
           folder.st_dev == trash.st_dev && folder.st_ino == trash.st_ino;
}

// What tells the folder of path, behind any link, from any other: its device and inode number, with its creation time
// where it has one, as a new folder can get the number of a deleted one. Empty when it can't be read.
QByteArray folderIdentity(const QString &path) {
    struct statx status {};
    if (::statx(AT_FDCWD, QFile::encodeName(QFileInfo(path).absolutePath()).constData(), 0, STATX_INO | STATX_BTIME,
                &status) != 0 || !(status.stx_mask & STATX_INO))
        return {};
    QByteArray identity = QByteArray::number(status.stx_dev_major) + ':' + QByteArray::number(status.stx_dev_minor) +
                          ' ' + QByteArray::number(quint64(status.stx_ino));
    if (status.stx_mask & STATX_BTIME)
        identity += ' ' + QByteArray::number(qint64(status.stx_btime.tv_sec)) + '.' +
                    QByteArray::number(status.stx_btime.tv_nsec);
    return identity;
}
}

Trashed trashedAt(const QString &path, const QString &trashPath) {
    if (trashPath.isEmpty())
        return {path, {}, {}, {}, {}};
    return {path, trashPath, trashSlot(trashPath).identity, trashInfo(trashPath), {}};
}

QString trashedFileError(const Trashed &file, bool *gone) {
    const QString name = QFileInfo(file.path).fileName();
    if (gone)
        *gone = false;
    if (file.trashPath.isEmpty())
        return QObject::tr("Photo Lab can't tell where the trash holds “%1”, so nothing was put back. You can restore "
                           "it with your file manager.").arg(name);
    const Slot slot = trashSlot(file.trashPath);
    // Identities compare only when both were read, with the same details; a folder or link is never the file.
    const bool comparable = !file.identity.isEmpty() &&
                            (slot.identity.isEmpty() || slot.identity.front() == file.identity.front());
    if (gone)
        *gone = slot.state == Slot::Empty ||
                (slot.state == Slot::Taken && comparable && slot.identity != file.identity);
    if (slot.state == Slot::Empty)
        return QObject::tr("“%1” is no longer in the trash, so it can't be put back.").arg(name);
    if (slot.state == Slot::Unknown)
        return QObject::tr("The trash that holds “%1” can't be read now, so nothing was put back. Try again when it "
                           "can.").arg(name);
    if (!comparable)
        return QObject::tr("Photo Lab can't tell whether the trash still holds “%1”, so nothing was put back. You can "
                           "restore it with your file manager.").arg(name);
    if (slot.identity != file.identity)
        return QObject::tr("The trash now holds another file in place of “%1”, so nothing was put back.").arg(name);
    return {};
}

void removeTrashInfo(const Trashed &file) {
    if (!file.info.isEmpty() && trashInfo(file.trashPath) == file.info)
        QFile::remove(trashInfoPath(file.trashPath));
}

bool isBack(const Trashed &file) {
    // Without a lasting inode number, a copy can look the same. What is in the trash's folder is only in the trash.
    return !file.identity.isEmpty() && (file.identity.front() == '1' || file.identity.front() == '3') &&
           stampOf(photofiles::fileStamp(file.path), file.identity) && !inTrashFolder(file.path, file.trashPath);
}

QString folderError(const Trashed &file) {
    const QFileInfo original(file.path);
    const QString folder = original.absolutePath();
    if (inTrashFolder(file.path, file.trashPath))
        return QObject::tr("The folder “%1” now leads to the trash, so “%2” can't be put back. Try again when the "
                           "original folder is back.").arg(folder, original.fileName());
    // A link that leads to no folder takes no file either, and Undo says that the folder is gone.
    if (!QFileInfo(folder).isSymLink() || !QFileInfo(folder).isDir() ||
        (!file.folder.isEmpty() && folderIdentity(file.path) == file.folder))
        return {};
    return QObject::tr("The folder “%1” is a link that doesn't seem to lead to the folder “%2” was in, so “%2” can't be "
                       "put back. Try again when the original folder is back.")
        .arg(folder, original.fileName());
}

bool hasExtraEntry(const QString &path, const QString &trashPath) {
    // A folder that became a link to the trash's folder has no entry of its own.
    return !trashPath.isEmpty() && stampOf(photofiles::fileStamp(path), trashSlot(trashPath).identity) &&
           !inTrashFolder(path, trashPath);
}

std::optional<Trashed> moveToTrash(const QString &path, QString *error, const QString &stamp, bool *extraEntry) {
    if (extraEntry)
        *extraEntry = false;
    if (!isRegularFile(path)) {
        if (error)
            *error = QObject::tr("“%1” is no longer there.").arg(QFileInfo(path).fileName());
        return std::nullopt;
    }
    const QByteArray folder = folderIdentity(path);
    // A file leaves its folder by a rename; where the folder can't change, QFile::moveToTrash would
    // link it into the trash and leave the link there when the original can't go.
    const bool folderWritable = ::access(QFile::encodeName(QFileInfo(path).absolutePath()).constData(), W_OK) == 0;
    QString trashPath;
    const bool moved = folderWritable && QFile::moveToTrash(path, &trashPath);
    const Name name = moved ? nameAt(path) : Name::Free;
    // Qt links the file into the trash and says it moved even when the original's name then can't go. With the
    // identity its stamp starts with, before the size and time, the file at path is the original, which stayed; any
    // other took its place, even one that the trash now holds too (issue #298).
    if (!moved || (name == Name::Taken &&
                   stampOf(photofiles::fileStamp(path), stamp.section(QLatin1Char(' '), 0, -3).toLatin1()))) {
        if (extraEntry)
            *extraEntry = moved && hasExtraEntry(path, trashPath);
        if (error)
            *error = QObject::tr("“%1” couldn't be moved to the trash, so it was left where it is.")
                         .arg(QFileInfo(path).fileName());
        return std::nullopt;
    }
    if (error && name == Name::Taken)
        *error = QObject::tr("Another file took the name of “%1” right after it went to the trash, so the move to the "
                             "trash stopped.").arg(QFileInfo(path).fileName());
    else if (error && name == Name::Unknown)
        *error = QObject::tr("The folder “%1” can't be read now, so the move to the trash stopped.")
                     .arg(QFileInfo(path).absolutePath());
    else if (error && trashPath.isEmpty())
        *error = QObject::tr("The move to the trash stopped after “%1”.").arg(QFileInfo(path).fileName());
    Trashed trashed = trashedAt(path, trashPath);
    trashed.folder = folder;
    // Another program can already have put another file there, which must never come back as this one. Qt 6.12
    // only links or renames, never copies, so the file keeps its identity, which its stamp starts with. Where a
    // move does change it, as for a file from a lower layer of an overlay filesystem, nobody can tell the two
    // apart. Either way the record has no identity, so nothing takes the file there for the original.
    if (!stamp.isEmpty() && !stampOf(stamp, trashed.identity))
        trashed.identity.clear();
    return trashed;
}

QString restoreFromTrash(const Trashed &file) {
    const QString name = QFileInfo(file.path).fileName();
    if (isBack(file))
        return {};
    if (const QString error = folderError(file); !error.isEmpty())
        return error;
    if (const QString error = trashedFileError(file); !error.isEmpty())
        return error;
    if (const Name at = nameAt(file.path); at != Name::Free)
        return nameError(at, file.path);
    int error = 0;
    if (!moveWithoutReplacing(file.trashPath, file.path, &error))
        return QObject::tr("“%1” couldn't be put back: %2").arg(name, QString::fromLocal8Bit(std::strerror(error)));
    removeTrashInfo(file);
    return {};
}
}

using photofiles::isFolder;
using photofiles::isRegularFile;
using photofiles::moveWithoutReplacing;
using photofiles::Name;
using photofiles::nameAt;
using photofiles::pathTaken;

namespace {
QString fileName(const QString &path) {
    return QFileInfo(path).fileName();
}

QString errorText(int error) {
    return QString::fromLocal8Bit(std::strerror(error));
}

// Moves a file or folder an operation moved to movedTo back to original, after the operation failed.
// Returns an empty string, or a sentence, starting with a space, that says where it was left.
QString moveBack(const QString &movedTo, const QString &original) {
    int code = 0;
    if (moveWithoutReplacing(movedTo, original, &code))
        return {};
    return QObject::tr(" “%1” couldn't be moved back to “%2”, so it is still at “%3”: %4.")
        .arg(fileName(original), QFileInfo(original).absolutePath(), movedTo, errorText(code));
}

QString unreadableFile(const QString &path) {
    return QObject::tr("Photo Lab can't read the status of “%1” now, so it can't move to the trash.")
        .arg(fileName(path));
}

QString unreadableFolder(const QString &sidecar) {
    return QObject::tr("Photo Lab can't read all of the folder “%1” now, so it can't tell whether another photo uses "
                       "the sidecar “%2”.").arg(QFileInfo(sidecar).absolutePath(), fileName(sidecar));
}

// Whether what is at path can be a photo: not a folder, and not a link to nothing. What can't be told counts, so the
// photo keeps its sidecar.
bool canBePhoto(const QString &path) {
    struct stat status {};
    if (::stat(QFile::encodeName(path).constData(), &status) == 0)
        return !S_ISDIR(status.st_mode);
    return errno != ENOENT && errno != ENOTDIR && errno != ELOOP;
}

// The file name of another photo in sidecar's folder with its base name, other than except, which shares
// the sidecar, whether cataloged or not: a file in any format import takes (issue #298). Empty when there
// is none, and nullopt when the folder can't be read to its end.
std::optional<QString> pairedFile(const QString &sidecar, const QSet<QString> &except) {
    const QFileInfo info(sidecar);
    const QString base = info.completeBaseName();
    const QDir folder = info.absoluteDir();
    // QDir would leave out why a listing is empty or ends early.
    DIR *entries = ::opendir(QFile::encodeName(folder.path()).constData());
    if (!entries)
        return std::nullopt;
    const auto close = qScopeGuard([entries] { ::closedir(entries); });
    for (;;) {
        errno = 0;
        const dirent *entry = ::readdir(entries);
        if (!entry)
            return errno == 0 ? std::optional(QString()) : std::nullopt;
        const QString name = QFile::decodeName(entry->d_name);
        const QFileInfo other(folder.filePath(name));
        if (other.completeBaseName() == base && !except.contains(other.filePath()) &&
            isImportablePhoto(name) && canBePhoto(other.filePath()))
            return name;
    }
}

// The files' names, each with its folder where two of them have the same name.
QStringList shownNames(const QStringList &paths) {
    QHash<QString, int> count;
    for (const auto &path : paths)
        ++count[fileName(path)];
    QStringList names;
    for (const auto &path : paths)
        names.append(count.value(fileName(path)) > 1 ? path : fileName(path));
    return names;
}

// Up to five names, so a message stays readable.
QString firstNames(const QStringList &names) {
    const QString shown = names.mid(0, 5).join(QStringLiteral(", "));
    return names.size() > 5 ? QObject::tr("%1, and %2 more").arg(shown).arg(names.size() - 5) : shown;
}

QString someNames(const QStringList &paths) {
    QStringList names;
    for (const auto &path : paths)
        names.append(QStringLiteral("“%1”").arg(fileName(path)));
    return firstNames(names);
}

// What to say of files that are in their folders while the trash holds them too, or empty for none. Those entries
// stay: removing one by its path could remove a file's last name. A notice can stay open while the files go to the
// trash again, so this says how it was (issue #298).
QString extraEntriesText(const QStringList &paths) {
    if (paths.isEmpty())
        return {};
    return paths.size() == 1
        ? QObject::tr("An extra entry for “%1” was left in the trash, as the file itself was in its folder.")
              .arg(fileName(paths.first()))
        : QObject::tr("Extra entries for %1 files were left in the trash, as the files themselves were in their "
                      "folders.")
              .arg(paths.size());
}

// A file that a stopped move to the trash couldn't put back.
struct NotBack {
    photofiles::Trashed file;
    // Where the trash has it, as far as that is known.
    enum State { Held, NoPath, Gone, Unsure } state;
    // For Held: why it didn't come back.
    QString reason;
    Name place;
    // Whether its photo left the catalog, so Undo has the file; and whether it is that photo.
    bool left = false;
    bool photo = false;
};

// What is known of the files that a stopped move couldn't put back, and what Undo can do. Each on its own up to
// two; more in groups with a few names each, so the message stays short (issue #298).
QString notBackText(const QList<NotBack> &files) {
    QString text;
    if (files.size() <= 2) {
        for (const auto &[file, state, reason, place, left, photo] : files) {
            const QString name = fileName(file.path);
            if (state == NotBack::Held)
                text += QObject::tr(" “%1” stays in the trash at “%2”: %3").arg(name, file.trashPath, reason);
            else if (state == NotBack::NoPath)
                text += QObject::tr(" “%1” went to the trash, but Photo Lab can't tell where it is there.").arg(name);
            else if (state == NotBack::Gone)
                text += QObject::tr(" “%1” went to the trash at “%2”, but Photo Lab can't find it there now.")
                            .arg(name, file.trashPath);
            else
                text += QObject::tr(" “%1” went to the trash at “%2”, but Photo Lab can't tell whether it is still "
                                    "there.").arg(name, file.trashPath);
            if (left && photo)
                text += (place == Name::Unknown
                             ? QObject::tr(" “%1” left the catalog, as its folder can't be read now and another file "
                                           "may have its name.")
                             : QObject::tr(" “%1” left the catalog, so its edits don't apply to the other file."))
                            .arg(name);
        }
    } else {
        // By what is known and the trash folder, in the order they went.
        QList<QList<NotBack>> groups;
        const auto folder = [](const NotBack &item) { return QFileInfo(item.file.trashPath).absolutePath(); };
        for (const auto &item : files) {
            const auto group = std::find_if(groups.begin(), groups.end(), [&](const auto &other) {
                const auto &first = other.first();
                return first.state == item.state && (item.state != NotBack::Held || first.place == item.place) &&
                       (item.state == NotBack::NoPath || folder(first) == folder(item));
            });
            if (group == groups.end())
                groups.append({item});
            else
                group->append(item);
        }
        for (const auto &group : std::as_const(groups)) {
            const auto &first = group.first();
            QStringList paths;
            for (const auto &item : group)
                paths.append(item.file.path);
            if (first.state == NotBack::Held)
                text += QObject::tr(" Still in the trash at “%1” (%2): %3. For example: %4")
                            .arg(folder(first), QString::number(paths.size()), someNames(paths), first.reason);
            else if (first.state == NotBack::NoPath)
                text += QObject::tr(" Went to the trash, but Photo Lab can't tell where they are there (%1): %2.")
                            .arg(QString::number(paths.size()), someNames(paths));
            else if (first.state == NotBack::Gone)
                text += QObject::tr(" Went to the trash at “%1”, but Photo Lab can't find them there now (%2): %3.")
                            .arg(folder(first), QString::number(paths.size()), someNames(paths));
            else
                text += QObject::tr(" Went to the trash at “%1”, but Photo Lab can't tell whether they are still there "
                                    "(%2): %3.").arg(folder(first), QString::number(paths.size()), someNames(paths));
        }
        const auto gone = [&](Name place) {
            return std::count_if(files.cbegin(), files.cend(), [place](const NotBack &item) {
                return item.left && item.photo && item.place == place;
            });
        };
        if (const auto count = gone(Name::Unknown))
            text += QObject::tr(" Photos that left the catalog, as their folder can't be read now and other files may "
                                "have their names: %1.").arg(count);
        if (const auto count = gone(Name::Taken))
            text += QObject::tr(" Photos that left the catalog, so their edits don't apply to the other files: %1.")
                        .arg(count);
    }

    QStringList photos, without, unknown;
    bool held = true, folderUnknown = false;
    for (const auto &item : files) {
        if (!item.left) {
            without.append(item.file.path);
            continue;
        }
        if (item.photo)
            photos.append(item.file.path);
        // Without the identity of each of its files, Undo refuses for all of them.
        if (item.file.identity.isEmpty())
            unknown.append(item.file.path);
        held = held && item.state == NotBack::Held;
        folderUnknown = folderUnknown || item.place == Name::Unknown;
    }
    if (!photos.isEmpty()) {
        const bool one = photos.size() == 1;
        const QString what = one ? someNames(photos) : QObject::tr("the photos that left the catalog");
        if (!unknown.isEmpty())
            text += QObject::tr(" Undo can't put back %1, as Photo Lab doesn't know which file in the trash is %2.")
                        .arg(what, someNames(unknown.mid(0, 1)));
        else if (one)
            text += (folderUnknown
                         ? QObject::tr(" Undo can put back %1 once its folder can be read and its name is free")
                         : QObject::tr(" Undo can put back %1 once its name is free")).arg(what) +
                    (held ? QStringLiteral(".") : QObject::tr(", if the trash holds it then."));
        else
            text += (folderUnknown
                         ? QObject::tr(" Undo can put back %1 once their folder can be read and their names are free")
                         : QObject::tr(" Undo can put back %1 once their names are free")).arg(what) +
                    (held ? QStringLiteral(".") : QObject::tr(", as far as the trash holds them then."));
    }
    if (!without.isEmpty())
        text += QObject::tr(" Undo can't put back: %1.").arg(someNames(without));
    return text;
}

// path, after the file or folder from moved to to.
QString movedPath(const QString &path, const QString &from, const QString &to, bool folder) {
    if (path == from)
        return to;
    if (folder && path.startsWith(from + QLatin1Char('/')))
        return to + path.mid(from.size());
    return path;
}
}

PhotoFiles::PhotoFiles(PhotoLibrary &library, CatalogSession &catalog, CollectionsController &collections,
                       Callbacks callbacks)
    : m_library(library), m_catalog(catalog), m_collections(collections), m_callbacks(std::move(callbacks)) {}

QString PhotoFiles::busyMessage() const {
    return tr("Photo Lab is busy with the catalog. Try again when it has finished.");
}

bool PhotoFiles::cataloged(const QString &path, const QString &except) const {
    const QString key = importPathKey(path);
    const QString inside = key + QLatin1Char('/');
    return std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const PhotoLibrary::Photo &photo) {
        if (!except.isEmpty() && photo.path == except)
            return false;
        const QString photoKey = importPathKey(photo.path);
        return photoKey == key || photoKey.startsWith(inside);
    });
}

QString PhotoFiles::openAfter(const QList<int> &rows) const {
    // The open photo stays open; if it goes, the next photo that stays opens, else the one before.
    const QSet<int> going(rows.cbegin(), rows.cend());
    const int selected = m_library.selected();
    if (m_library.contains(selected) && !going.contains(selected))
        return m_library.photo(selected).key();
    for (int row = std::max(selected, 0); row < m_library.count(); ++row)
        if (!going.contains(row))
            return m_library.photo(row).key();
    for (int row = std::min(selected, m_library.count() - 1); row >= 0; --row)
        if (!going.contains(row))
            return m_library.photo(row).key();
    return {};
}

PhotoFiles::Undo PhotoFiles::take(QList<int> rows) {
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    Undo undo;
    undo.albums = m_collections.albumList();
    undo.orders = m_collections.orders();
    for (const int row : std::as_const(rows))
        undo.photos.append({row, m_library.photo(row)});
    // The albums, orders, and photo model change once for all the photos (issue #244).
    QSet<QString> ids;
    for (auto row = rows.crbegin(); row != rows.crend(); ++row) {
        const auto &photo = m_library.photo(*row);
        CatalogPhoto record{photo.id, photo.path, photo.size, photo.edits(), {}, photo.culling};
        record.copyOf = photo.copyOf;
        record.versionName = photo.versionName;
        record.remove = true;
        ids.insert(photo.id);
        m_callbacks.forgetPhoto(photo.key());
        m_catalog.enqueue(record);
    }
    m_collections.forgetPhotos(ids);
    m_library.removeRows(rows);
    return undo;
}

void PhotoFiles::putBack(const Undo &undo) {
    m_callbacks.rowsChanging();
    m_library.insertAt(undo.photos);
    QSet<QString> ids;
    for (const auto &[row, photo] : undo.photos)
        ids.insert(photo.id);
    m_catalog.dropQueuedRemovals(ids);
    // In library order, so an original is saved before its copies, which name it. Each goes before the
    // next photo that stayed, and so after the ones put back before it.
    for (const auto &entry : undo.photos) {
        const int row = m_library.rowForKey(entry.second.key());
        const auto &photo = m_library.photo(row);
        int next = row + 1;
        while (m_library.contains(next) && ids.contains(m_library.photo(next).id))
            ++next;
        CatalogPhoto record{photo.id, photo.path, photo.size, photo.edits(), QFileInfo(photo.path).absolutePath(),
                            photo.culling};
        record.pngExifOrientation = photo.pngExifOrientation;
        record.history = photo.catalogHistory();
        record.snapshots = photo.snapshots;
        record.metadata = photo.metadata;
        record.source = photo.source;
        record.copyOf = photo.copyOf;
        record.versionName = photo.versionName;
        if (m_library.contains(next))
            record.placeBefore = m_library.photo(next).id;
        m_catalog.enqueue(record);
    }
    m_collections.restorePhotos(undo.albums, undo.orders, ids);
    m_catalog.queueSave();
    emit rowsChanged(undo.photos.isEmpty() ? QString() : undo.photos.first().second.key());
}

QString PhotoFiles::pathInCatalog(const Undo &undo) const {
    QSet<QString> restored;
    for (const auto &[row, photo] : undo.photos)
        restored.insert(photo.id);
    // The originals' paths in the library, read once rather than once per photo (issue #244).
    std::optional<QSet<QString>> originals;
    for (const auto &[row, photo] : undo.photos) {
        if (!photo.copyOf.isEmpty()) {
            if (!restored.contains(photo.copyOf) && m_library.rowForKey(photo.copyOf) < 0)
                return tr("The original of “%1” is no longer in the catalog, so it can't be put back.")
                    .arg(fileName(photo.path));
            continue;
        }
        if (!originals) {
            originals.emplace();
            for (const auto &other : m_library.photos())
                if (other.copyOf.isEmpty())
                    originals->insert(importPathKey(other.path));
        }
        if (originals->contains(importPathKey(photo.path)))
            return tr("“%1” is in the catalog again, so it can't be put back.").arg(fileName(photo.path));
    }
    return {};
}

QString PhotoFiles::dropGone(const QStringList &gone) {
    Undo &last = m_undo.last();
    // The originals an undo can still bring back, by this record or an older one.
    QSet<QString> originals;
    for (const auto &undo : std::as_const(m_undo))
        for (const auto &[row, photo] : undo.photos)
            if (photo.copyOf.isEmpty())
                originals.insert(photo.id);
    const auto quoted = [](const QString &path) { return QStringLiteral("“%1”").arg(fileName(path)); };
    const QSet<QString> goneFiles(gone.cbegin(), gone.cend());
    QStringList files, copies, stay;
    for (const auto &path : gone)
        files.append(quoted(path));
    decltype(last.photos) photos;
    // The files of the photos that can still come back.
    QSet<QString> wanted;
    // The photos that leave: their ids, and their rows, ascending.
    QSet<QString> leftIds;
    QList<int> leftRows;
    for (const auto &[row, photo] : std::as_const(last.photos)) {
        const bool lost = !photo.copyOf.isEmpty() && !originals.contains(photo.copyOf) &&
                          m_library.rowForKey(photo.copyOf) < 0;
        if (lost)
            copies.append(quoted(photo.path) + QStringLiteral(" (%1)").arg(photo.versionName));
        if (lost || goneFiles.contains(photo.path)) {
            leftIds.insert(photo.id);
            leftRows.append(row);
            continue;
        }
        // Its row in a library without the photos that left the record.
        photos.append({row - int(leftRows.size()), photo});
        wanted.unite({photo.path, sidecarPathFor(photo.path)});
    }
    if (files.isEmpty() && copies.isEmpty())
        return {};
    last.photos = photos;
    last.files.removeIf([&](const photofiles::Trashed &file) {
        if (goneFiles.contains(file.path))
            return true;
        // A sidecar whose photo is gone stays in the trash.
        if (!wanted.contains(file.path))
            stay.append(quoted(file.path));
        return !wanted.contains(file.path);
    });
    // The older records count rows and album places with the photos that left, which would have been back in the
    // library before them. In turn, find the rows they would have had there, and take those out.
    for (auto undo = m_undo.rbegin(); undo != m_undo.rend(); ++undo) {
        for (auto &album : undo->albums)
            album.photoIds.removeIf([&](const QString &id) { return leftIds.contains(id); });
        if (undo == m_undo.rbegin())
            continue;
        qsizetype before = 0;
        int added = 0;
        for (auto &[row, photo] : undo->photos) {
            for (; before < leftRows.size() && leftRows[before] + added < row; ++before)
                leftRows[before] += added;
            row -= int(before);
            ++added;
        }
        for (; before < leftRows.size(); ++before)
            leftRows[before] += added;
    }
    QString message = tr("Nothing was put back.");
    if (!files.isEmpty())
        message += tr(" Some files are no longer in the trash, or were replaced there by another file: %1.")
                       .arg(firstNames(files));
    if (!stay.isEmpty())
        message += tr(" Left in the trash, as its photo is gone: %1.").arg(firstNames(stay));
    if (!copies.isEmpty())
        message += tr(" Can't come back, as the original is gone: %1.").arg(firstNames(copies));
    if (!photos.isEmpty())
        message += tr(" Undo again to bring back the rest.");
    else
        message += last.kind == Undo::Delete ? tr(" This move to the trash can't be undone any more.")
                                             : tr(" This removal can't be undone any more.");
    if (photos.isEmpty())
        m_undo.removeLast();
    emit undoChanged();
    return message;
}

QString PhotoFiles::remove(const QStringList &keys) {
    // Only once every earlier change is saved: an undo then always queues after the removal's save, never
    // in the same save, which would drop the photos put back with the removal.
    if (!m_catalog.enabled() || !m_callbacks.canEdit() || !m_catalog.canBackup())
        return busyMessage();
    QList<int> rows;
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (!m_library.contains(row) || m_library.photo(row).id.isEmpty())
            continue;
        rows.append(row);
        // An original takes its virtual copies with it (maintainer decision D1).
        const auto &photo = m_library.photo(row);
        if (photo.copyOf.isEmpty())
            for (int other = 0; other < m_library.count(); ++other)
                if (m_library.photo(other).copyOf == photo.id)
                    rows.append(other);
    }
    if (rows.isEmpty())
        return tr("Mark the photos to remove from the catalog.");
    m_callbacks.rowsChanging();
    const QString open = openAfter(rows);
    m_undo.append(take(rows));
    m_catalog.queueSave();
    emit undoChanged();
    emit rowsChanged(open);
    emit statusChanged(35);
    return {};
}

QVariantMap PhotoFiles::deletePlan(const QStringList &keys) const {
    QStringList names, sidecars, stamps, sidecarStamps;
    QSet<QString> deleted;
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (!m_library.contains(row))
            continue;
        const auto &photo = m_library.photo(row);
        const QString name = fileName(photo.path);
        if (!photo.copyOf.isEmpty())
            return {{"error", tr("“%1” (%2) is a virtual copy, which has no file of its own. Remove it from the "
                                 "catalog instead.").arg(name, photo.versionName)}};
        const auto copies = std::count_if(m_library.photos().cbegin(), m_library.photos().cend(),
                                          [&](const PhotoLibrary::Photo &other) { return other.copyOf == photo.id; });
        if (copies > 0)
            return {{"error", tr("“%1” still has virtual copies (%2). Remove them from the catalog first, then move "
                                 "it to the trash.").arg(name).arg(copies)}};
        const auto stamp = photofiles::fileStamp(photo.path);
        if (!stamp)
            return {{"error", unreadableFile(photo.path)}};
        if (stamp->isEmpty())
            return {{"error", tr("“%1” isn't at its saved location, so there is nothing to move to the trash. "
                                 "Remove it from the catalog instead.").arg(name)}};
        if (!deleted.contains(photo.path)) {
            deleted.insert(photo.path);
            names.append(photo.path);
            stamps.append(*stamp);
        }
    }
    if (names.isEmpty())
        return {{"error", tr("Mark the photos to move to the trash.")}};
    // A sidecar goes too, unless another photo that stays still uses it, cataloged or only on disk, as in a
    // RAW+JPEG pair.
    for (const auto &path : std::as_const(names)) {
        const QString sidecar = sidecarPathFor(path);
        const bool shared = std::any_of(m_library.photos().cbegin(), m_library.photos().cend(),
                                        [&](const PhotoLibrary::Photo &other) {
                                            return !deleted.contains(other.path) && sidecarPathFor(other.path) == sidecar;
                                        });
        if (shared || sidecars.contains(sidecar))
            continue;
        const auto stamp = photofiles::fileStamp(sidecar);
        if (!stamp)
            return {{"error", unreadableFile(sidecar)}};
        if (stamp->isEmpty())
            continue;
        const auto paired = pairedFile(sidecar, deleted);
        if (!paired)
            return {{"error", unreadableFolder(sidecar) + tr(" Nothing was moved to the trash.")}};
        if (!paired->isEmpty())
            continue;
        sidecars.append(sidecar);
        sidecarStamps.append(*stamp);
    }
    return {{"error", QString()}, {"names", shownNames(names)}, {"sidecars", shownNames(sidecars)},
            {"keys", keys}, {"paths", names}, {"sidecarPaths", sidecars}, {"stamps", stamps + sidecarStamps}};
}

QVariantMap PhotoFiles::moveToTrash(const QVariantMap &confirmed) {
    const QStringList keys = confirmed.value("keys").toStringList();
    QVariantMap plan = deletePlan(keys);
    if (!plan.value("error").toString().isEmpty())
        return plan;
    if (!m_callbacks.canEdit() || !m_catalog.canBackup()) {
        plan = confirmed;
        plan.insert("notice", busyMessage());
        return plan;
    }
    for (const auto *part : {"error", "names", "sidecars", "paths", "sidecarPaths", "stamps"})
        if (plan.value(part).toStringList() != confirmed.value(part).toStringList()) {
            plan.insert("notice", tr("The files changed while this was open, so nothing was moved: check the new "
                                     "list and confirm again."));
            return plan;
        }
    const QStringList originals = plan.value("paths").toStringList();
    const QStringList files = originals + plan.value("sidecarPaths").toStringList();
    const QStringList stamps = plan.value("stamps").toStringList();
    QStringList ids;
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (m_library.contains(row) && originals.contains(m_library.photo(row).path))
            ids.append(m_library.photo(row).id);
    }

    struct Result {
        QString error;
        // What went to the trash: every file, or after an error those of photos whose place another file took.
        QList<photofiles::Trashed> files;
    };
    m_catalog.beginTransfer();
    auto *watcher = new QFutureWatcher<Result>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, ids] {
        const auto result = watcher->result();
        watcher->deleteLater();
        m_catalog.finishTransfer(result.error, 36);
        if (!result.files.isEmpty()) {
            QList<int> rows;
            for (const auto &id : ids)
                if (const int row = m_library.rowForKey(id);
                    m_library.contains(row) && std::any_of(result.files.cbegin(), result.files.cend(), [&](const auto &file) {
                        return file.path == m_library.photo(row).path;
                    }))
                    rows.append(row);
            m_callbacks.rowsChanging();
            const QString open = openAfter(rows);
            Undo undo = take(rows);
            undo.kind = Undo::Delete;
            undo.files = result.files;
            m_undo.append(undo);
            m_catalog.queueSave();
            emit undoChanged();
            emit rowsChanged(open);
            if (result.error.isEmpty())
                emit statusChanged(36);
        }
        emit finished(QStringLiteral("delete"), result.error);
    });
    watcher->setFuture(QtConcurrent::run([files, stamps, originals, catalogLock = m_catalog.lock()] {
        Q_UNUSED(catalogLock);
        Result result;
        for (qsizetype i = 0; i < files.size(); ++i) {
            const QString &path = files[i];
            QString error;
            std::optional<photofiles::Trashed> trashed;
            bool extraEntry = false;
            // Each file is checked again right before it moves (issue #298). The originals have left by the time
            // a sidecar does, so any photo beside it now, also under the name of one of them, still uses it.
            // The listing can take long, so the stamp comes after it.
            const auto paired = i < originals.size() ? std::optional(QString()) : pairedFile(path, {});
            const auto stamp = photofiles::fileStamp(path);
            if (!stamp)
                error = unreadableFile(path);
            else if (!paired)
                error = unreadableFolder(path) + tr(" The move to the trash stopped.");
            else if (*stamp != stamps[i])
                error = tr("“%1” changed after you confirmed, so the move to the trash stopped.").arg(fileName(path));
            else if (!paired->isEmpty())
                error = tr("“%1” is now beside the sidecar “%2” and uses it, so the move to the trash stopped.")
                            .arg(*paired, fileName(path));
            else
                trashed = photofiles::moveToTrash(path, &error, stamps[i], &extraEntry);
            if (trashed)
                result.files.append(*trashed);
            if (!error.isEmpty()) {
                // Nothing is half done: what already went comes back from the trash, or the error says what is
                // known of it. A photo whose place another file took, or may have taken where that can't be read,
                // leaves the catalog, as confirmed, so its edits never apply to that file. Undo has it, with its
                // sidecar if that didn't come back either, and finds out later whether the trash still holds them.
                QList<NotBack> notBack;
                QSet<QString> left;
                QStringList extra;
                if (extraEntry)
                    extra.append(path);
                for (qsizetype at = result.files.size() - 1; at >= 0; --at) {
                    const auto &done = result.files[at];
                    QString stays = photofiles::restoreFromTrash(done);
                    // Someone else can have put the very file back.
                    if (stays.isEmpty() || photofiles::fileStamp(done.path) == stamps[at]) {
                        if (photofiles::hasExtraEntry(done.path, done.trashPath))
                            extra.append(done.path);
                        continue;
                    }
                    // The system's own reasons have no full stop.
                    if (!stays.endsWith(QLatin1Char('.')))
                        stays += QLatin1Char('.');
                    const Name place = nameAt(done.path);
                    // It can have left the trash, or come into it again, since the attempt.
                    bool gone = false;
                    const bool held = photofiles::trashedFileError(done, &gone).isEmpty();
                    const bool photo = at < originals.size();
                    if (photo && place != Name::Free)
                        left.unite({done.path, sidecarPathFor(done.path)});
                    notBack.prepend({done, held                       ? NotBack::Held
                                           : done.trashPath.isEmpty() ? NotBack::NoPath
                                           : gone                     ? NotBack::Gone
                                                                      : NotBack::Unsure,
                                     stays, place, false, photo});
                }
                QList<photofiles::Trashed> kept;
                for (auto &item : notBack)
                    if ((item.left = left.contains(item.file.path)))
                        kept.append(item.file);
                error += notBackText(notBack);
                if (!extra.isEmpty())
                    error += QLatin1Char(' ') + extraEntriesText(extra);
                return Result{error, kept};
            }
        }
        return result;
    }));
    return {};
}

QString PhotoFiles::rename(const QString &key, const QString &name) {
    const int row = m_library.rowForKey(key);
    if (!m_library.contains(row))
        return tr("Choose a photo to rename.");
    const auto photo = m_library.photo(row);
    const QFileInfo current(photo.path);
    if (!photofiles::isValidName(name))
        return tr("Type a name without “/”, control characters, or spaces at either end.");
    if (name == current.fileName())
        return tr("The photo already has this name.");
    if (QFileInfo(name).suffix().compare(current.suffix(), Qt::CaseInsensitive) != 0 || QFileInfo(name).completeBaseName().isEmpty())
        return tr("Keep the extension “.%1”, so the photo still opens as it did.").arg(current.suffix());
    if (!isRegularFile(photo.path))
        return tr("“%1” isn't at its saved location, so it can't be renamed.").arg(current.fileName());
    const QString target = current.absoluteDir().filePath(name);
    if (pathTaken(target))
        return tr("“%1” is already taken in this folder. Choose another name.").arg(name);
    if (cataloged(target, photo.path))
        return tr("“%1” is the name of another photo in the catalog, even if its file is missing. Choose another "
                  "name.").arg(name);
    // The sidecar moves with it. One another photo shares, cataloged or only on disk, as in a RAW+JPEG pair,
    // can't follow both, so that photo keeps its name.
    const QString sidecar = sidecarPathFor(photo.path);
    const QString sidecarTarget = sidecarPathFor(target);
    const bool moveSidecar = isRegularFile(sidecar) && sidecar != sidecarTarget;
    if (moveSidecar) {
        const auto paired = pairedFile(sidecar, {photo.path});
        QString other = paired.value_or(QString());
        for (const auto &cataloged : m_library.photos())
            if (other.isEmpty() && cataloged.path != photo.path && sidecarPathFor(cataloged.path) == sidecar)
                other = fileName(cataloged.path);
        if (!other.isEmpty())
            return tr("“%1” shares its sidecar “%2” with “%3”. Renaming only one of them would separate it from its "
                      "sidecar, so it keeps its name.").arg(current.fileName(), fileName(sidecar), other);
        if (!paired)
            return unreadableFolder(sidecar) + tr(" The photo keeps its name.");
    }
    if (moveSidecar && pathTaken(sidecarTarget))
        return tr("The sidecar name “%1” is already taken in this folder. Choose another name.")
            .arg(fileName(sidecarTarget));
    if (!m_callbacks.canEdit() || !m_catalog.canBackup())
        return busyMessage();

    const QString previous = photo.path;
    const QString original = photo.copyOf.isEmpty() ? photo.id : photo.copyOf;
    m_catalog.beginTransfer();
    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, eventLock, original, previous, target, moveSidecar, sidecar, sidecarTarget] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (error.isEmpty()) {
            // The catalog moved every photo of the file; so does the library.
            for (int row = 0; row < m_library.count(); ++row) {
                auto &photo = m_library.photo(row);
                if (photo.path != previous)
                    continue;
                photo.path = target;
                if (moveSidecar && photo.sidecarName == fileName(sidecar))
                    photo.sidecarName = fileName(sidecarTarget);
            }
            movePaths(previous, target, original);
            m_library.rebuildModel();
            emit pathsChanged();
        }
        m_catalog.finishTransfer(error, 37);
        emit finished(QStringLiteral("rename"), error);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(), id = photo.id,
                                          previous, target, moveSidecar, sidecar, sidecarTarget] {
        Q_UNUSED(catalogLock);
        int code = 0;
        if (!moveWithoutReplacing(previous, target, &code))
            return code == EEXIST ? tr("“%1” is already taken in this folder. Choose another name.").arg(fileName(target))
                                  : tr("The photo couldn't be renamed: %1").arg(errorText(code));
        if (moveSidecar && !moveWithoutReplacing(sidecar, sidecarTarget, &code)) {
            if (const QString stuck = moveBack(target, previous); !stuck.isEmpty())
                return tr("The sidecar couldn't be renamed: %1.").arg(errorText(code)) + stuck;
            return tr("The sidecar couldn't be renamed, so the photo keeps its name: %1").arg(errorText(code));
        }
        const QString error = relinkCatalogPhoto(catalog, id, previous, target);
        if (!error.isEmpty())
            return error + (moveSidecar ? moveBack(sidecarTarget, sidecar) : QString()) + moveBack(target, previous);
        return error;
    }));
    return {};
}

QString PhotoFiles::createFolder(const QString &parent, const QString &name) {
    const QString folder = QDir::cleanPath(parent);
    if (!QFileInfo(folder).isAbsolute() || !isFolder(folder))
        return tr("Choose a folder to create the new folder in.");
    if (!photofiles::isValidName(name))
        return tr("Type a name without “/”, control characters, or spaces at either end.");
    if (!m_catalog.enabled() || !m_callbacks.canEdit())
        return busyMessage();
    const QString target = QDir(folder).filePath(name);
    if (pathTaken(target))
        return tr("“%1” is already taken in this folder. Choose another name.").arg(name);
    if (cataloged(target))
        return tr("Photos in the catalog are recorded in “%1”, even if their files are missing. Choose another name.")
            .arg(name);
    if (::mkdir(QFile::encodeName(target).constData(), 0777) != 0)
        return tr("The folder couldn't be created: %1").arg(errorText(errno));
    m_library.model()->addCreatedFolder(target);
    emit statusChanged(38);
    return {};
}

QString PhotoFiles::renameFolder(const QString &folder, const QString &name) {
    if (!photofiles::isValidName(name))
        return tr("Type a name without “/”, control characters, or spaces at either end.");
    const QString from = QDir::cleanPath(folder);
    if (name == QFileInfo(from).fileName())
        return tr("The folder already has this name.");
    return moveFolderTo(from, QFileInfo(from).absoluteDir().filePath(name), QStringLiteral("renameFolder"), 39);
}

QString PhotoFiles::moveFolder(const QString &folder, const QString &parent) {
    const QString from = QDir::cleanPath(folder);
    const QString into = QDir::cleanPath(parent);
    if (!QFileInfo(into).isAbsolute() || !isFolder(into))
        return tr("Choose an existing folder to move it into.");
    if (into == from || into.startsWith(from + QLatin1Char('/')))
        return tr("A folder can't move into itself.");
    if (into == QFileInfo(from).absolutePath())
        return tr("The folder is already there.");
    return moveFolderTo(from, QDir(into).filePath(QFileInfo(from).fileName()), QStringLiteral("moveFolder"), 40);
}

QString PhotoFiles::moveFolderTo(const QString &from, const QString &target, const QString &operation, int status) {
    if (!m_library.model()->folders().contains(from))
        return tr("Choose a folder from the library's folders.");
    if (!isFolder(from))
        return tr("“%1” isn't there any more, so it can't be changed.").arg(fileName(from));
    const QString name = fileName(target);
    if (pathTaken(target))
        return tr("“%1” is already taken there. Choose another name or folder.").arg(name);
    if (cataloged(target))
        return tr("Photos in the catalog are recorded in “%1”, even if their files are missing. Choose another name "
                  "or folder.").arg(name);
    if (!m_catalog.enabled() || !m_callbacks.canEdit() || !m_catalog.canBackup())
        return busyMessage();

    m_catalog.beginTransfer();
    auto *watcher = new QFutureWatcher<QString>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, from, target, operation, status] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (error.isEmpty()) {
            for (int row = 0; row < m_library.count(); ++row) {
                auto &photo = m_library.photo(row);
                photo.path = movedPath(photo.path, from, target, true);
            }
            movePaths(from, target);
            const QString shown = m_library.libraryModel().folder();
            m_library.model()->moveCreatedFolders(from, target);
            m_library.rebuildModel();
            if (!shown.isEmpty())
                m_library.libraryModel().setFolder(movedPath(shown, from, target, true));
            emit pathsChanged();
        }
        m_catalog.finishTransfer(error, status);
        emit finished(operation, error);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(), from, target] {
        Q_UNUSED(catalogLock);
        int code = 0;
        if (!moveWithoutReplacing(from, target, &code))
            return code == EEXIST || code == ENOTEMPTY
                ? tr("“%1” is already taken there. Choose another name or folder.").arg(fileName(target))
                : tr("The folder couldn't be moved: %1").arg(errorText(code));
        const QString error = moveCatalogFolder(catalog, from, target);
        return error.isEmpty() ? error : error + moveBack(target, from);
    }));
    return {};
}

QStringList PhotoFiles::folderTargets(const QString &folder) const {
    const QString from = QDir::cleanPath(folder);
    const QString parent = QFileInfo(from).absolutePath();
    QSet<QString> targets;
    for (const auto &known : m_library.model()->folders())
        for (QString folder = known; !folder.isEmpty() && folder != QDir::rootPath();) {
            if (targets.contains(folder))
                break;
            targets.insert(folder);
            const QString up = QFileInfo(folder).absolutePath();
            folder = up == folder ? QString() : up;
        }
    QStringList result;
    for (const auto &target : std::as_const(targets))
        if (target != from && target != parent && !target.startsWith(from + QLatin1Char('/')) && isFolder(target))
            result.append(target);
    result.sort();
    return result;
}

void PhotoFiles::movePaths(const QString &from, const QString &to, const QString &original) {
    const bool folder = original.isEmpty();
    // A photo renamed from a path whose file went to the trash is another photo, which took the name since. What
    // the record of that trash and the ones before it hold at that path stays there, but for the renamed photo's
    // own copies (issue #298).
    bool another = false;
    for (auto undo = m_undo.rbegin(); undo != m_undo.rend(); ++undo) {
        another = another || (!folder && std::any_of(undo->files.cbegin(), undo->files.cend(), [&](const auto &file) {
                                  return file.path == from;
                              }));
        for (auto &[row, photo] : undo->photos)
            if (!another || photo.copyOf == original)
                photo.path = movedPath(photo.path, from, to, folder);
        if (folder)
            for (auto &file : undo->files)
                file.path = movedPath(file.path, from, to, true);
    }
}

QString PhotoFiles::undo() {
    if (m_undo.isEmpty())
        return tr("There is nothing to undo.");
    // Only once the removal is saved, as for remove itself.
    if (!m_catalog.enabled() || !m_callbacks.canEdit() || !m_catalog.canBackup())
        return busyMessage();
    // The trash must still hold every file of the record, whatever else has taken its name there. Files that are
    // gone for good leave the record, so Undo works for the rest, but not while another can't be read (issue #298).
    // A file that is at its path, as when it never left its folder, is back already and needs no trash.
    QStringList gone;
    for (const auto &file : m_undo.constLast().files) {
        if (photofiles::isBack(file))
            continue;
        // The step stays, also with the trash emptied: the original folder can still hold the file.
        if (const QString error = photofiles::folderError(file); !error.isEmpty())
            return error;
        bool isGone = false;
        const QString error = photofiles::trashedFileError(file, &isGone);
        if (!error.isEmpty() && !isGone)
            return error;
        // It can still be in a folder that can't be read.
        if (const Name at = nameAt(file.path); isGone && at == Name::Unknown)
            return photofiles::nameError(at, file.path);
        if (isGone)
            gone.append(file.path);
    }
    if (const QString error = dropGone(gone); !error.isEmpty())
        return error;
    const Undo &last = m_undo.constLast();
    if (const QString error = pathInCatalog(last); !error.isEmpty())
        return error;
    if (last.kind == Undo::Remove) {
        const Undo undo = m_undo.takeLast();
        putBack(undo);
        emit undoChanged();
        emit statusChanged(41);
        return {};
    }
    for (const auto &file : last.files) {
        if (photofiles::isBack(file))
            continue;
        const QString name = fileName(file.path);
        if (const Name at = nameAt(file.path); at != Name::Free)
            return photofiles::nameError(at, file.path);
        // A folder that moved, with a link to it at its old path, is still there (issue #298).
        if (!QFileInfo(QFileInfo(file.path).absolutePath()).isDir())
            return tr("The folder “%1” was in is gone, so it can't be put back.").arg(name);
    }

    const QList<photofiles::Trashed> files = last.files;
    // With what to say of extra entries in the trash once it worked.
    struct Result {
        QString error;
        QString notice;
    };
    m_catalog.beginTransfer();
    auto *watcher = new QFutureWatcher<Result>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, files] {
        const auto [error, notice] = watcher->result();
        watcher->deleteLater();
        m_catalog.finishTransfer(error, 42);
        // Nothing else could change the undo records while the transfer held the catalog.
        if (error.isEmpty() && !m_undo.isEmpty() && m_undo.constLast().files == files) {
            const Undo undo = m_undo.takeLast();
            putBack(undo);
            emit undoChanged();
            emit statusChanged(42);
            // One that is still shown, as on which catalog opened, stays.
            if (const QString shown = m_catalog.notice(); !notice.isEmpty() && !shown.contains(notice))
                m_catalog.setNotice(shown.isEmpty() ? notice : shown + QLatin1Char(' ') + notice);
        }
        emit finished(QStringLiteral("undoDelete"), error);
    });
    watcher->setFuture(QtConcurrent::run([files, catalogLock = m_catalog.lock()] {
        Q_UNUSED(catalogLock);
        // Every file comes back, or none does. What the trash still has of one that is back already stays there.
        QList<photofiles::Trashed> restored;
        QStringList extra;
        for (const auto &file : files) {
            if (photofiles::isBack(file)) {
                if (photofiles::hasExtraEntry(file.path, file.trashPath))
                    extra.append(file.path);
                continue;
            }
            int code = 0;
            // Checked again right before its move: its folder or the trash may have changed since the check above.
            QString error = photofiles::folderError(file);
            if (error.isEmpty())
                error = photofiles::trashedFileError(file);
            if (error.isEmpty() && !moveWithoutReplacing(file.trashPath, file.path, &code))
                error = tr("“%1” couldn't be put back: %2").arg(fileName(file.path), errorText(code));
            if (!error.isEmpty()) {
                for (const auto &moved : std::as_const(restored))
                    error += moveBack(moved.path, moved.trashPath);
                return Result{error, {}};
            }
            restored.append(file);
        }
        for (const auto &file : std::as_const(restored))
            photofiles::removeTrashInfo(file);
        return Result{{}, extraEntriesText(extra)};
    }));
    return {};
}

QVariantMap PhotoFiles::undoState() const {
    if (m_undo.isEmpty())
        return {{"kind", QString()}, {"count", 0}};
    const auto &last = m_undo.constLast();
    return {{"kind", last.kind == Undo::Remove ? QStringLiteral("remove") : QStringLiteral("delete")},
            {"count", int(last.photos.size())}};
}

void PhotoFiles::clear() {
    m_library.model()->clearCreatedFolders();
    if (m_undo.isEmpty())
        return;
    m_undo.clear();
    emit undoChanged();
}
