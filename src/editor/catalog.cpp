#include "catalog.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

namespace {
constexpr int schemaVersion = 2;
constexpr int applicationId = 0x50484c42;  // PHLB
constexpr auto controls = std::array{
    "exposure", "contrast", "highlights", "shadows", "saturation", "warmth",
    "texture", "clarity", "dehaze", "vignette", "grain", "glow"
};
static_assert(controls.size() == Adjustments::Count);

class Connection {
public:
    Connection(const QString &path, bool create) : name(QUuid::createUuid().toString()),
        database(QSqlDatabase::addDatabase("QSQLITE", name)) {
        database.setDatabaseName(path);
        if (!create && !QFileInfo::exists(path)) {
            error = QStringLiteral("The catalog file is missing.");
            return;
        }
        if (!database.open())
            error = database.lastError().text();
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

QString encodeRecipe(const Adjustments &edits) {
    QJsonObject recipe{{"rotation", edits.rotation}};
    for (size_t i = 0; i < controls.size(); ++i)
        recipe.insert(QLatin1String(controls[i]), edits.values[i]);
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

    for (size_t i = 0; i < controls.size(); ++i) {
        const auto control = static_cast<Adjustments::Control>(i);
        const auto storedControl = recipe.value(QLatin1String(controls[i]));
        const int value = storedControl.isUndefined() ? 0 : storedControl.toInt(1000);
        if (value < Adjustments::minimum(control) || value > Adjustments::maximum(control))
            return false;
        edits.values[i] = value;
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
    if (ok) {
        // Materialize the legacy import order so it survives backup and VACUUM.
        ok = query.exec("ALTER TABLE photos ADD COLUMN import_order INTEGER NOT NULL DEFAULT 0")
          && query.exec("UPDATE photos SET import_order = rowid")
          && query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)")
          && query.exec("CREATE TABLE catalog_state (singleton INTEGER PRIMARY KEY CHECK(singleton = 1), "
                        "selection TEXT NOT NULL)")
          && query.exec("PRAGMA user_version = 2");
    }
    if (ok && database.commit())
        return {};
    const QString error = ok ? database.lastError().text() : query.lastError().text();
    database.rollback();
    return error;
}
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

    Connection connection(path, true);
    result.error = connection.error;
    if (result.error.isEmpty())
        result.error = migrate(connection.database);
    if (!result.error.isEmpty())
        return result;

    QSqlQuery query(connection.database);
    if (!query.exec("SELECT id, path, width, height, recipe FROM photos ORDER BY import_order")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        CatalogPhoto photo{query.value(0).toString(), query.value(1).toString(),
                           QSize(query.value(2).toInt(), query.value(3).toInt()), {}};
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
    result.lock = std::move(lock);
    return result;
}

QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection) {
    Connection connection(path, false);
    if (!connection.error.isEmpty())
        return connection.error;
    auto &database = connection.database;
    if (!database.transaction())
        return database.lastError().text();

    QSqlQuery query(database);
    if (!query.prepare("INSERT INTO photos(id, path, width, height, recipe, import_order) "
                       "VALUES (?, ?, ?, ?, ?, (SELECT COALESCE(MAX(import_order), 0) + 1 FROM photos)) "
                       "ON CONFLICT(id) DO UPDATE SET recipe = excluded.recipe")) {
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
        if (!query.exec()) {
            const QString error = query.lastError().text();
            database.rollback();
            return error;
        }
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
