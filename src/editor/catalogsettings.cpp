#include "catalogsettings.h"

#include "catalog.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>

namespace {
constexpr int fileVersion = 1;
// Far more than ten paths and a schedule; a larger file isn't a settings file.
constexpr qint64 maximumFileBytes = 1024 * 1024;

const QString timeFormat = QStringLiteral("yyyyMMdd-HHmmss-zzz");

bool absolutePath(const QJsonValue &value) {
    return value.isString() && !value.toString().isEmpty() && QDir::isAbsolutePath(value.toString());
}

std::optional<QJsonObject> readObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maximumFileBytes)
        return std::nullopt;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.read(maximumFileBytes + 1), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    return document.object();
}

// The settings from the file's JSON, or nullopt when anything is missing, of the wrong type, or out of
// range.
std::optional<CatalogSettings> readSettings(const QJsonObject &root) {
    CatalogSettings settings;
    const int version = root.value("version").toInt(-1);
    if (version < 1 || version > fileVersion)
        return std::nullopt;
    const auto current = root.value("currentCatalog");
    if (!current.isUndefined()) {
        if (!absolutePath(current))
            return std::nullopt;
        settings.current = current.toString();
    }
    const auto recent = root.value("recentCatalogs");
    if (!recent.isUndefined()) {
        if (!recent.isArray())
            return std::nullopt;
        for (const auto &entry : recent.toArray()) {
            if (!absolutePath(entry))
                return std::nullopt;
            if (!settings.recent.contains(entry.toString()))
                settings.recent.append(entry.toString());
        }
    }
    const auto backup = root.value("backupSchedule");
    if (!backup.isUndefined()) {
        if (!backup.isObject())
            return std::nullopt;
        const auto object = backup.toObject();
        const auto interval = backupIntervalFromName(object.value("interval").toString());
        const auto folder = object.value("folder"), keep = object.value("keep");
        if (!interval || !(folder.isUndefined() || folder.isString()) || !(keep.isUndefined() || keep.isDouble()))
            return std::nullopt;
        settings.backup = {*interval, folder.toString(), keep.toInt(-1)};
        if (keep.isUndefined())
            settings.backup.keep = 0;
        if (keep.isDouble() && keep.toDouble() != settings.backup.keep)
            return std::nullopt;
        if (!isValidBackupSchedule(settings.backup))
            return std::nullopt;
    }
    const auto last = root.value("lastBackups");
    if (!last.isUndefined()) {
        if (!last.isObject())
            return std::nullopt;
        const auto object = last.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            const auto time = QDateTime::fromString(it.value().toString(), Qt::ISODateWithMs);
            if (!QDir::isAbsolutePath(it.key()) || !it.value().isString() || !time.isValid())
                return std::nullopt;
            settings.lastBackups.insert(it.key(), time.toUTC());
        }
    }
    return settings;
}
}  // namespace

QString catalogSettingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/catalogs.json";
}

CatalogSettings loadCatalogSettings(const QString &path) {
    if (!QFile::exists(path))
        return {};
    const auto root = readObject(path);
    if (const auto settings = root ? readSettings(*root) : std::nullopt)
        return *settings;
    CatalogSettings unreadable;
    unreadable.error = QCoreApplication::translate("CatalogSettings", "The catalog settings file %1 can't be read.").arg(path);
    return unreadable;
}

QString saveCatalogSettings(const QString &path, const CatalogSettings &settings) {
    if (!isValidBackupSchedule(settings.backup))
        return QStringLiteral("The backup schedule is invalid.");
    QJsonObject root{{"version", fileVersion},
                     {"recentCatalogs", QJsonArray::fromStringList(settings.recent)},
                     {"backupSchedule", QJsonObject{{"interval", backupIntervalName(settings.backup.interval)},
                                                    {"folder", settings.backup.folder},
                                                    {"keep", settings.backup.keep}}}};
    if (!settings.current.isEmpty())
        root.insert("currentCatalog", settings.current);
    QJsonObject last;
    for (auto it = settings.lastBackups.cbegin(); it != settings.lastBackups.cend(); ++it)
        last.insert(it.key(), it.value().toUTC().toString(Qt::ISODateWithMs));
    root.insert("lastBackups", last);
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("The folder could not be created.");
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit())
        return QStringLiteral("The file could not be written.");
    return {};
}

QString catalogKey(const QString &path) {
    const QFileInfo file(path);
    if (const QString canonical = file.canonicalFilePath(); !canonical.isEmpty())
        return canonical;
    // A catalog not made yet: its folder resolved, when that exists.
    const QString folder = QFileInfo(file.absolutePath()).canonicalFilePath();
    return folder.isEmpty() ? QDir::cleanPath(file.absoluteFilePath()) : QDir(folder).filePath(file.fileName());
}

void rememberCatalog(CatalogSettings &settings, const QString &path) {
    const QString key = catalogKey(path);
    settings.current = key;
    settings.recent.removeIf([&](const QString &entry) { return catalogKey(entry) == key; });
    settings.recent.prepend(key);
    while (settings.recent.size() > maxRecentCatalogs)
        settings.recent.removeLast();
}

QString backupIntervalName(BackupInterval interval) {
    switch (interval) {
    case BackupInterval::EveryExit:
        return QStringLiteral("exit");
    case BackupInterval::Daily:
        return QStringLiteral("daily");
    case BackupInterval::Weekly:
        return QStringLiteral("weekly");
    case BackupInterval::Off:
        break;
    }
    return QStringLiteral("off");
}

std::optional<BackupInterval> backupIntervalFromName(const QString &name) {
    for (auto interval : {BackupInterval::Off, BackupInterval::EveryExit, BackupInterval::Daily, BackupInterval::Weekly})
        if (backupIntervalName(interval) == name)
            return interval;
    return std::nullopt;
}

bool isValidBackupSchedule(const BackupSchedule &schedule) {
    if (schedule.keep < 0 || schedule.keep > maxBackupKeep)
        return false;
    if (!schedule.folder.isEmpty() && !QDir::isAbsolutePath(schedule.folder))
        return false;
    return schedule.interval == BackupInterval::Off || !schedule.folder.isEmpty();
}

bool backupDue(const BackupSchedule &schedule, const QDateTime &last, const QDateTime &now) {
    switch (schedule.interval) {
    case BackupInterval::Off:
        return false;
    case BackupInterval::EveryExit:
        return true;
    case BackupInterval::Daily:
        return !last.isValid() || last.secsTo(now) >= 24 * 60 * 60;
    case BackupInterval::Weekly:
        return !last.isValid() || last.secsTo(now) >= 7 * 24 * 60 * 60;
    }
    return false;
}

QString scheduledBackupPrefix(const QString &catalog) {
    const QString key = catalogKey(catalog);
    const QByteArray hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
    return QStringLiteral("photolab-%1-%2-").arg(QFileInfo(key).completeBaseName(), QString::fromLatin1(hash));
}

ScheduledBackup writeScheduledBackup(const QString &catalog, const BackupSchedule &schedule, const QDateTime &now) {
    ScheduledBackup result;
    const QFileInfo folder(schedule.folder);
    if (schedule.folder.isEmpty() || !folder.isDir() || !folder.isWritable()) {
        result.error = QCoreApplication::translate("CatalogSettings", "The backup folder %1 doesn't exist or can't be written.")
                           .arg(schedule.folder);
        return result;
    }
    const QString prefix = scheduledBackupPrefix(catalog);
    const QString path = QDir(folder.absoluteFilePath()).filePath(
        prefix + now.toUTC().toString(timeFormat) + QStringLiteral(".sqlite3"));
    if (const QFileInfo existing(path); existing.exists() || existing.isSymLink()) {
        result.error = QCoreApplication::translate("CatalogSettings", "The backup %1 already exists.").arg(path);
        return result;
    }
    result.error = backupCatalog(catalog, path);
    if (!result.error.isEmpty())
        return result;
    result.path = path;
    if (schedule.keep <= 0)
        return result;

    // Only this catalog's scheduled backups, by their exact names, and only regular files.
    const QRegularExpression name(QStringLiteral("^%1\\d{8}-\\d{6}-\\d{3}\\.sqlite3$")
                                      .arg(QRegularExpression::escape(prefix)));
    QStringList backups;
    for (const auto &entry : QDir(folder.absoluteFilePath()).entryInfoList(QDir::Files | QDir::Hidden | QDir::System))
        if (!entry.isSymLink() && entry.isFile() && name.match(entry.fileName()).hasMatch())
            backups.append(entry.fileName());
    // Their names hold the time, so the newest sort last.
    std::sort(backups.begin(), backups.end());
    const QString written = QFileInfo(path).fileName();
    for (qsizetype i = 0; i < backups.size() - schedule.keep; ++i) {
        if (backups[i] == written)
            continue;
        const QString old = QDir(folder.absoluteFilePath()).filePath(backups[i]);
        if (QFile::remove(old))
            result.pruned.append(old);
    }
    return result;
}
