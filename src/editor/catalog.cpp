#include "catalog.h"
#include "imaging/photo_io.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QUuid>
#include <cerrno>
#include <fcntl.h>
#include <system_error>

namespace {
constexpr int schemaVersion = 6;
constexpr int applicationId = 0x50484c42;  // PHLB

enum class OpenMode { Create, Existing, ReadOnly };

class Connection {
public:
    // busyTimeout, in milliseconds, replaces the driver's default wait for other clients' locks.
    Connection(const QString &path, OpenMode mode, int busyTimeout = -1) : name(QUuid::createUuid().toString()),
        database(QSqlDatabase::addDatabase("QSQLITE", name)) {
        database.setDatabaseName(path);
        QStringList options;
        if (mode == OpenMode::ReadOnly)
            options.append(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (busyTimeout >= 0)
            options.append(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(busyTimeout));
        database.setConnectOptions(options.join(';'));
        if (mode != OpenMode::Create && !QFileInfo::exists(path)) {
            error = QStringLiteral("The catalog file is missing.");
            return;
        }
        if (!database.open()) {
            error = database.lastError().text();
            return;
        }
        QSqlQuery query(database);
        if (!query.exec("PRAGMA foreign_keys = ON"))
            error = query.lastError().text();
    }

    ~Connection() {
        database.close();
        database = {};
        QSqlDatabase::removeDatabase(name);
    }

    QString name;
    QSqlDatabase database;
    QString error;
};

QString encodeLibraryFilter(const LibraryFilter &filter) {
    const QJsonObject object{{"search", filter.search}, {"minimumRating", filter.minimumRating},
                             {"flag", filter.flag}, {"label", filter.label}, {"order", filter.order}};
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

bool decodeLibraryFilter(const QString &encoded, LibraryFilter &filter) {
    const auto object = QJsonDocument::fromJson(encoded.toUtf8()).object();
    if (!object.value("search").isString())
        return false;
    filter = {object.value("search").toString(), object.value("minimumRating").toInt(-1),
              object.value("flag").toInt(-2), object.value("label").toInt(-2),
              object.value("order").toInt(-1)};
    return filter.isValid();
}

bool validAlbums(const QList<CatalogAlbum> &albums) {
    bool hasQuickCollection = false;
    QSet<QString> stacked;
    for (const auto &album : albums) {
        if (album.id == QuickCollectionId) {
            if (album.kind != CatalogAlbum::Manual)
                return false;
            hasQuickCollection = true;
        } else if (album.id.isEmpty() || album.name.trimmed().isEmpty()) {
            return false;
        }
        switch (album.kind) {
        case CatalogAlbum::Manual:
            break;
        case CatalogAlbum::Smart:
            if (!album.photoIds.isEmpty() || !album.filter.isValid())
                return false;
            break;
        case CatalogAlbum::Stack:
            if (album.photoIds.size() < 2)
                return false;
            for (const auto &id : album.photoIds) {
                if (stacked.contains(id))
                    return false;
                stacked.insert(id);
            }
            break;
        default:
            return false;
        }
    }
    return hasQuickCollection;
}

// Photo deletion cascades through album_members, so a stack can lose members outside
// Photo Lab. Load keeps the catalog usable: a photo stays in the first stack that holds
// it by album order, and stacks left with fewer than two members are dropped.
void dropUndersizedStacks(QList<CatalogAlbum> &albums, const QList<CatalogPhoto> &photos) {
    QSet<QString> known;
    for (const auto &photo : photos)
        known.insert(photo.id);
    QSet<QString> stacked;
    for (auto album = albums.begin(); album != albums.end();) {
        if (album->kind != CatalogAlbum::Stack) {
            ++album;
            continue;
        }
        QStringList members;
        for (const auto &id : std::as_const(album->photoIds)) {
            if (known.contains(id) && !stacked.contains(id) && !members.contains(id))
                members.append(id);
        }
        if (members.size() < 2) {
            album = albums.erase(album);
            continue;
        }
        for (const auto &id : std::as_const(members))
            stacked.insert(id);
        album->photoIds = members;
        ++album;
    }
}

QString encodeRecipe(const Adjustments &edits) {
    QJsonObject recipe{{"rotation", edits.rotation}};
    for (const auto &row : adjustmentTable)
        recipe.insert(QLatin1String(row.key), edits.values[row.control]);
    if (edits.crop.isValid()) {
        recipe.insert("crop", QJsonObject{{"x", edits.crop.x()}, {"y", edits.crop.y()},
                                         {"width", edits.crop.width()}, {"height", edits.crop.height()}});
    }
    return QString::fromUtf8(QJsonDocument(recipe).toJson(QJsonDocument::Compact));
}

bool decodeRecipe(const QString &stored, const QSize &size, Adjustments &edits) {
    const auto document = QJsonDocument::fromJson(stored.toUtf8());
    if (!document.isObject())
        return false;
    const auto recipe = document.object();
    const auto rotation = recipe.value("rotation");
    edits.rotation = rotation.isUndefined() ? 0 : rotation.toInt(-1);
    if (edits.rotation < 0 || edits.rotation > 3)
        return false;

    for (const auto &row : adjustmentTable) {
        const auto storedControl = recipe.value(QLatin1String(row.key));
        const int value = storedControl.isUndefined() ? 0 : storedControl.toInt(1000);
        if (value < row.minimum || value > row.maximum)
            return false;
        edits.values[row.control] = value;
    }
    if (!recipe.contains("crop"))
        return true;
    const auto crop = recipe.value("crop").toObject();
    const int x = crop.value("x").toInt(-1);
    const int y = crop.value("y").toInt(-1);
    const int width = crop.value("width").toInt(0);
    const int height = crop.value("height").toInt(0);
    const QSize rotated = edits.rotation % 2 ? size.transposed() : size;
    if (x < 0 || y < 0 || width <= 0 || height <= 0 ||
        qint64(x) + width > rotated.width() || qint64(y) + height > rotated.height())
        return false;
    edits.crop = QRect(x, y, width, height);
    return true;
}

QString migrate(QSqlDatabase &database) {
    QSqlQuery query(database);
    if (!query.exec("PRAGMA user_version") || !query.next())
        return query.lastError().text();
    const int version = query.value(0).toInt();
    query.finish();
    if (version < 0 || version > schemaVersion)
        return QStringLiteral("Unsupported catalog version %1.").arg(version);
    if (!query.exec("PRAGMA application_id") || !query.next())
        return query.lastError().text();
    const int storedId = query.value(0).toInt();
    query.finish();
    if (storedId != (version == 0 ? 0 : applicationId))
        return QStringLiteral("This database is not a Photo Lab catalog.");
    if (version == schemaVersion)
        return {};
    if (!database.transaction())
        return database.lastError().text();

    // Version 1 stored photos and recipes before there was a saved selection.
    bool ok = true;
    if (version == 0) {
        ok = query.exec("SELECT name FROM sqlite_schema WHERE type = 'table'") && !query.next();
        query.finish();
        if (!ok) {
            database.rollback();
            return QStringLiteral("This database is not a Photo Lab catalog.");
        }
        ok = query.exec("CREATE TABLE photos (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL UNIQUE, "
                        "width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL)")
          && query.exec(QStringLiteral("PRAGMA application_id = %1").arg(applicationId));
    }
    if (ok && version < 2) {
        // Materialize the legacy import order so it survives backup and VACUUM.
        ok = query.exec("ALTER TABLE photos ADD COLUMN import_order INTEGER NOT NULL DEFAULT 0")
          && query.exec("UPDATE photos SET import_order = rowid")
          && query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)")
          && query.exec("CREATE TABLE catalog_state (singleton INTEGER PRIMARY KEY CHECK(singleton = 1), "
                        "selection TEXT NOT NULL)")
          && query.exec("PRAGMA user_version = 2");
    }
    if (ok && version < 3) {
        // Add folder column for library grid grouping
        ok = query.exec("ALTER TABLE photos ADD COLUMN folder TEXT NOT NULL DEFAULT ''")
          && query.exec("CREATE INDEX photos_folder ON photos(folder)")
          && query.exec("PRAGMA user_version = 3");
    }
    if (ok && version < 4) {
        ok = query.exec("ALTER TABLE photos ADD COLUMN rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5)")
          && query.exec("ALTER TABLE photos ADD COLUMN flag INTEGER NOT NULL DEFAULT 0 CHECK(flag BETWEEN -1 AND 1)")
          && query.exec("ALTER TABLE photos ADD COLUMN color_label INTEGER NOT NULL DEFAULT 0 CHECK(color_label BETWEEN 0 AND 5)")
          && query.exec("PRAGMA user_version = 4");
    }
    if (ok && version < 5) {
        ok = query.exec("CREATE TABLE albums (id TEXT PRIMARY KEY NOT NULL, name TEXT NOT NULL, "
                        "position INTEGER NOT NULL UNIQUE, CHECK(id = 'quick-collection' OR length(trim(name)) > 0))")
          && query.exec("CREATE TABLE album_members (album_id TEXT NOT NULL REFERENCES albums(id) ON DELETE CASCADE, "
                        "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, position INTEGER NOT NULL, "
                        "PRIMARY KEY (album_id, photo_id), UNIQUE (album_id, position))")
          && query.exec("INSERT INTO albums VALUES ('quick-collection', '', 0)")
          && query.exec("PRAGMA user_version = 5");
    }
    if (ok) {
        ok = query.exec("ALTER TABLE albums ADD COLUMN kind INTEGER NOT NULL DEFAULT 0 CHECK(kind BETWEEN 0 AND 2)")
          && query.exec("ALTER TABLE albums ADD COLUMN rule TEXT NOT NULL DEFAULT ''")
          && query.exec("PRAGMA user_version = 6");
    }
    if (ok && database.commit())
        return {};
    const QString error = ok ? database.lastError().text() : query.lastError().text();
    database.rollback();
    return error;
}
}

int catalogSchemaVersion() {
    return schemaVersion;
}

CatalogContents loadCatalog(const QString &path) {
    CatalogContents result;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        result.error = QStringLiteral("Could not create the catalog directory.");
        return result;
    }
    auto lock = std::make_shared<QLockFile>(path + ".lock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock()) {
        result.error = lock->error() == QLockFile::LockFailedError
            ? QStringLiteral("The catalog is already open in another Photo Lab window.")
            : QStringLiteral("Could not lock the catalog file.");
        return result;
    }

    // An unreadable catalog still needs its lock so only this window can recover it.
    result.lock = std::move(lock);
    Connection connection(path, OpenMode::Create);
    result.error = connection.error;
    if (result.error.isEmpty())
        result.error = migrate(connection.database);
    if (!result.error.isEmpty())
        return result;

    QSqlQuery query(connection.database);
    if (!query.exec("SELECT id, path, width, height, recipe, folder, rating, flag, color_label FROM photos ORDER BY import_order")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        CatalogPhoto photo{query.value(0).toString(), query.value(1).toString(),
                           QSize(query.value(2).toInt(), query.value(3).toInt()), {},
                           query.value(5).toString(),
                           {query.value(6).toInt(), query.value(7).toInt(), query.value(8).toInt()}};
        if (photo.id.isEmpty() || !QFileInfo(photo.path).isAbsolute() || photo.size.isEmpty() ||
            !decodeRecipe(query.value(4).toString(), photo.size, photo.edits)) {
            result.error = QStringLiteral("The catalog contains an invalid photo record.");
            return result;
        }
        result.photos.append(std::move(photo));
    }
    if (query.lastError().isValid() || !query.exec("SELECT selection FROM catalog_state WHERE singleton = 1")) {
        result.error = query.lastError().text();
        return result;
    }
    if (query.next())
        result.selection = query.value(0).toString();
    if (!query.exec("PRAGMA foreign_key_check(album_members)")) {
        result.error = query.lastError().text();
        return result;
    }
    if (query.next()) {
        result.error = QStringLiteral("The catalog contains an invalid album membership.");
        return result;
    }
    if (!query.exec("SELECT albums.id, albums.name, album_members.photo_id, albums.kind, albums.rule FROM albums "
                    "LEFT JOIN album_members ON album_members.album_id = albums.id "
                    "ORDER BY albums.position, album_members.position")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        const QString id = query.value(0).toString();
        if (result.albums.isEmpty() || result.albums.constLast().id != id) {
            const int kind = query.value(3).toInt();
            CatalogAlbum album{id, query.value(1).toString(), {}, static_cast<CatalogAlbum::Kind>(kind)};
            if (kind < CatalogAlbum::Manual || kind > CatalogAlbum::Stack ||
                (album.kind == CatalogAlbum::Smart && !decodeLibraryFilter(query.value(4).toString(), album.filter))) {
                result.error = QStringLiteral("The catalog contains an invalid collection rule.");
                return result;
            }
            result.albums.append(std::move(album));
        }
        if (!query.value(2).isNull())
            result.albums.last().photoIds.append(query.value(2).toString());
    }
    if (query.lastError().isValid()) {
        result.error = query.lastError().text();
        return result;
    }
    dropUndersizedStacks(result.albums, result.photos);
    if (!validAlbums(result.albums))
        result.error = QStringLiteral("The catalog contains invalid album, stack, or smart collection data.");
    return result;
}

namespace {
bool writeAlbums(QSqlQuery &query, const QList<CatalogAlbum> &albums) {
    if (!query.exec("DELETE FROM albums") ||
        !query.prepare("INSERT INTO albums(id, name, position, kind, rule) VALUES (?, ?, ?, ?, ?)"))
        return false;
    for (qsizetype index = 0; index < albums.size(); ++index) {
        query.bindValue(0, albums[index].id);
        query.bindValue(1, albums[index].name.isNull() ? QStringLiteral("") : albums[index].name);
        query.bindValue(2, index);
        query.bindValue(3, albums[index].kind);
        query.bindValue(4, albums[index].kind == CatalogAlbum::Smart
                            ? encodeLibraryFilter(albums[index].filter) : QStringLiteral(""));
        if (!query.exec())
            return false;
    }
    if (!query.prepare("INSERT INTO album_members(album_id, photo_id, position) VALUES (?, ?, ?)"))
        return false;
    for (const auto &album : albums) {
        for (qsizetype index = 0; index < album.photoIds.size(); ++index) {
            query.bindValue(0, album.id);
            query.bindValue(1, album.photoIds[index]);
            query.bindValue(2, index);
            if (!query.exec())
                return false;
        }
    }
    return true;
}
}

QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection,
                    const std::optional<QList<CatalogAlbum>> &albums) {
    Connection connection(path, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    auto &database = connection.database;
    if (!database.transaction())
        return database.lastError().text();

    QSqlQuery query(database);
    if (!query.prepare("INSERT INTO photos(id, path, width, height, recipe, import_order, folder, rating, flag, color_label) "
                       "VALUES (?, ?, ?, ?, ?, (SELECT COALESCE(MAX(import_order), 0) + 1 FROM photos), ?, ?, ?, ?) "
                       "ON CONFLICT(id) DO UPDATE SET recipe = excluded.recipe, rating = excluded.rating, "
                       "flag = excluded.flag, color_label = excluded.color_label")) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }
    for (const auto &photo : photos) {
        query.bindValue(0, photo.id);
        query.bindValue(1, photo.path);
        query.bindValue(2, photo.size.width());
        query.bindValue(3, photo.size.height());
        query.bindValue(4, encodeRecipe(photo.edits));
        query.bindValue(5, photo.folder);
        query.bindValue(6, photo.culling.rating);
        query.bindValue(7, photo.culling.flag);
        query.bindValue(8, photo.culling.label);
        if (!query.exec()) {
            const QString error = query.lastError().text();
            database.rollback();
            return error;
        }
    }

    if (albums && !validAlbums(*albums)) {
        database.rollback();
        return QStringLiteral("The catalog contains invalid album, stack, or smart collection data.");
    }
    if (albums && !writeAlbums(query, *albums)) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }

    if (query.prepare("INSERT INTO catalog_state(singleton, selection) VALUES (1, ?) "
                      "ON CONFLICT(singleton) DO UPDATE SET selection = excluded.selection")) {
        query.addBindValue(selection.isNull() ? QStringLiteral("") : selection);
        if (query.exec() && database.commit())
            return {};
    }
    const QString error = query.lastError().isValid() ? query.lastError().text() : database.lastError().text();
    database.rollback();
    return error;
}

QString relinkCatalogPhoto(const QString &catalog, const QString &id,
                           const QString &previousPath, const QString &newPath) {
    Connection connection(catalog, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    QSqlQuery query(connection.database);
    if (!query.prepare("UPDATE photos SET path = ?, folder = ? WHERE id = ? AND path = ?"))
        return query.lastError().text();
    query.addBindValue(newPath);
    query.addBindValue(QFileInfo(newPath).absolutePath());
    query.addBindValue(id);
    query.addBindValue(previousPath);
    if (!query.exec())
        return query.lastError().text();
    if (query.numRowsAffected() != 1)
        return QObject::tr("The original’s catalog entry changed. Try again.");
    return {};
}

namespace {
QString makeSnapshot(QSqlDatabase &database, const QString &destination) {
    QSqlQuery query(database);
    if (!query.exec("PRAGMA application_id") || !query.next())
        return query.lastError().text();
    if (query.value(0).toInt() != applicationId)
        return QStringLiteral("This database is not a Photo Lab catalog.");
    query.finish();
    if (!query.exec("PRAGMA user_version") || !query.next())
        return query.lastError().text();
    const int version = query.value(0).toInt();
    if (version < 1 || version > schemaVersion)
        return QStringLiteral("Unsupported catalog version %1.").arg(version);
    query.finish();

    if (!query.prepare("VACUUM INTO ?"))
        return query.lastError().text();
    query.addBindValue(destination);
    if (!query.exec())
        return query.lastError().text();
    return {};
}

QString makeSnapshot(const QString &source, const QString &destination) {
    Connection connection(source, OpenMode::ReadOnly);
    if (!connection.error.isEmpty())
        return connection.error;
    return makeSnapshot(connection.database, destination);
}

QStringList journalSuffixes(const QString &path) {
    QStringList suffixes;
    for (const auto &suffix : {"-journal", "-wal", "-shm"}) {
        const QFileInfo file(path + suffix);
        if (file.exists() || file.isSymLink())
            suffixes.append(QString::fromLatin1(suffix));
    }
    return suffixes;
}

QString destinationJournalError() {
    return QStringLiteral("The destination has SQLite journal files.");
}

enum class Destination { File, StandaloneCatalog };

QString copyAtomically(const QString &source, const QString &destination, Destination kind = Destination::File) {
    if (kind == Destination::StandaloneCatalog && !journalSuffixes(destination).isEmpty())
        return destinationJournalError();

    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return input.errorString();

    QSaveFile output(destination);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) ||
        !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return output.errorString();

    while (!input.atEnd()) {
        const QByteArray data = input.read(1024 * 1024);
        if (data.isEmpty())
            return input.errorString();
        if (output.write(data) != data.size())
            return output.errorString();
    }
    // Only publish a database file if SQLite cannot pair it with an older journal.
    if (kind == Destination::StandaloneCatalog && !journalSuffixes(destination).isEmpty())
        return destinationJournalError();
    return output.commit() ? QString() : output.errorString();
}

bool isLiveCatalogFile(const QString &path, const QString &other) {
    for (const QString &suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm"),
                                  QStringLiteral("-journal"), QStringLiteral(".lock")}) {
        if (sameFile(path + suffix, other))
            return true;
    }
    return false;
}

QString lockRecoveryFile(QFile &file) {
    const QFileInfo info(file.fileName());
    if (!info.isFile() || info.isSymLink())
        return QStringLiteral("The damaged catalog or its journal is not a regular file.");
    if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
        return file.errorString();

    // Linux open-file-description locks conflict with SQLite's POSIX locks
    // and stay held when the archive copy opens and closes a separate descriptor.
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    if (fcntl(file.handle(), F_OFD_SETLK, &lock) != -1)
        return {};
    const int error = errno;
    if (error == EACCES || error == EAGAIN)
        return QStringLiteral("Could not lock the damaged catalog. Close other database tools and try again.");
    return QStringLiteral("Could not lock the damaged catalog for safe recovery: %1")
        .arg(QString::fromStdString(std::error_code(error, std::generic_category()).message()));
}

QString recoverUnreadableCatalog(const QString &path, const QString &replacement,
                                 QTemporaryDir &recovery, QString &recoveryPath) {
    QFile original(path);
    auto error = lockRecoveryFile(original);
    if (!error.isEmpty())
        return error;

    // WAL-mode connections lock the shared-memory file separately.
    const auto suffixes = journalSuffixes(path);
    QFile shm(path + "-shm");
    if (suffixes.contains("-shm")) {
        error = lockRecoveryFile(shm);
        if (!error.isEmpty())
            return error;
    }

    const QString previous = recovery.filePath("catalog.sqlite3");
    error = copyAtomically(path, previous);
    if (!error.isEmpty())
        return error;
    for (const auto &suffix : suffixes) {
        error = copyAtomically(path + suffix, previous + suffix);
        if (!error.isEmpty())
            return error;
    }

    // Keep a complete, separately named catalog family before touching the live
    // paths, including if the process stops while detaching the old journals.
    recovery.setAutoRemove(false);
    recoveryPath = previous;
    if (journalSuffixes(path) != suffixes)
        return QStringLiteral("The damaged catalog's journal files changed while preparing recovery.");
    QTemporaryDir detached(recovery.filePath(".detached-XXXXXX"));
    if (!detached.isValid())
        return detached.errorString();

    QStringList moved;
    for (const auto &suffix : suffixes) {
        QFile sidecar(path + suffix);
        if (!sidecar.rename(detached.filePath("catalog.sqlite3" + suffix))) {
            error = sidecar.errorString();
            break;
        }
        moved.append(suffix);
    }
    if (error.isEmpty())
        error = copyAtomically(replacement, path, Destination::StandaloneCatalog);
    if (error.isEmpty())
        return {};

    for (const auto &suffix : moved) {
        QFile sidecar(detached.filePath("catalog.sqlite3" + suffix));
        if (!sidecar.rename(path + suffix))
            error += QStringLiteral(" Could not reattach %1. The archived files are in %2.").arg(suffix, recovery.path());
    }
    return error;
}

QString verifySnapshot(const QString &path) {
    Connection connection(path, OpenMode::ReadOnly);
    if (!connection.error.isEmpty())
        return connection.error;
    QSqlQuery query(connection.database);
    if (!query.exec("PRAGMA integrity_check") || !query.next())
        return query.lastError().text();
    if (query.value(0).toString() != "ok" || query.next())
        return QStringLiteral("The catalog backup failed its integrity check.");
    return {};
}
}

QString backupCatalog(const QString &path, const QString &destination) {
    const QFileInfo target(destination);
    const QString resolved = target.isSymLink() ? target.canonicalFilePath() : target.absoluteFilePath();
    if (resolved.isEmpty())
        return QStringLiteral("Choose a backup destination with a valid file path.");
    if (isLiveCatalogFile(path, resolved))
        return QStringLiteral("Choose a destination outside the active catalog files.");
    if (!journalSuffixes(resolved).isEmpty())
        return QStringLiteral("The backup destination has SQLite journal files. Choose a new backup filename.");
    QTemporaryDir staging;
    if (!staging.isValid())
        return staging.errorString();
    const auto snapshot = staging.filePath("snapshot.sqlite3");
    const auto error = makeSnapshot(path, snapshot);
    return error.isEmpty() ? copyAtomically(snapshot, resolved, Destination::StandaloneCatalog) : error;
}

CatalogRestore restoreCatalog(const QString &path, const QString &source, bool currentReadable) {
    CatalogRestore result;
    if (isLiveCatalogFile(path, source)) {
        result.error = QStringLiteral("Choose a backup file rather than the active catalog.");
        return result;
    }

    QTemporaryDir staging;
    if (!staging.isValid()) {
        result.error = staging.errorString();
        return result;
    }
    const auto candidate = staging.filePath("backup.sqlite3");
    result.error = makeSnapshot(source, candidate);
    if (result.error.isEmpty())
        result.error = verifySnapshot(candidate);
    if (!result.error.isEmpty())
        return result;
    result.catalog = loadCatalog(candidate);
    result.catalog.lock.reset();
    if (!result.catalog.error.isEmpty()) {
        result.error = result.catalog.error;
        return result;
    }

    // Rebuild only Photo Lab's schema and data. A backup can contain unrelated SQLite objects.
    const auto replacement = staging.filePath("replacement.sqlite3");
    {
        const auto empty = loadCatalog(replacement);
        result.error = empty.error;
        if (result.error.isEmpty())
            result.error = saveCatalog(replacement, result.catalog.photos, result.catalog.selection, result.catalog.albums);
    }
    if (!result.error.isEmpty())
        return result;

    const QString journalError = QStringLiteral(
        "The active catalog has SQLite journal files. Close other database tools and try again.");
    if (currentReadable && !journalSuffixes(path).isEmpty()) {
        result.error = journalError;
        return result;
    }
    if (QFileInfo::exists(path)) {
        const auto recoveryDir = QFileInfo(path).absoluteDir().filePath("catalog-recovery");
        if (!QDir().mkpath(recoveryDir)) {
            result.error = QStringLiteral("Could not create the catalog recovery folder.");
            return result;
        }
        QTemporaryDir recovery(QDir(recoveryDir).filePath("before-restore-XXXXXX"));
        if (!recovery.isValid()) {
            result.error = recovery.errorString();
            return result;
        }
        if (!currentReadable) {
            result.error = recoverUnreadableCatalog(path, replacement, recovery, result.recoveryPath);
            return result;
        }

        // Other SQLite clients keep the replaced file open, so a transaction of theirs that
        // straddled the swap would be lost or leave a journal beside the restored catalog. Hold an
        // exclusive lock from the recovery copy until the swap, and refuse while anyone else has
        // the catalog open in a transaction. Connections in this process are locked out as well.
        Connection guard(path, OpenMode::Existing, 500);
        result.error = guard.error;
        QSqlQuery lock(guard.database);
        if (result.error.isEmpty() && (!lock.exec("PRAGMA locking_mode = EXCLUSIVE") ||
                                       !lock.exec("BEGIN EXCLUSIVE") || !lock.exec("COMMIT")))
            result.error = QStringLiteral(
                "Another program is using the active catalog. Close other database tools and try again.");
        if (result.error.isEmpty() && !journalSuffixes(path).isEmpty())
            result.error = journalError;
        if (!result.error.isEmpty())
            return result;

        const auto snapshot = staging.filePath("previous.sqlite3");
        const QString previous = recovery.filePath("catalog.sqlite3");
        result.error = makeSnapshot(guard.database, snapshot);
        if (result.error.isEmpty())
            result.error = copyAtomically(snapshot, previous, Destination::StandaloneCatalog);
        if (!result.error.isEmpty())
            return result;
        recovery.setAutoRemove(false);
        result.recoveryPath = previous;
        result.error = !journalSuffixes(path).isEmpty()
            ? journalError : copyAtomically(replacement, path, Destination::StandaloneCatalog);
        return result;
    }
    result.error = copyAtomically(replacement, path, Destination::StandaloneCatalog);
    return result;
}
