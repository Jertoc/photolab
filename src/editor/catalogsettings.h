#pragma once

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QStringList>
#include <optional>

// Which catalog is open, the catalogs opened recently, and scheduled catalog backups (issue #243), kept
// per user in $XDG_CONFIG_HOME/photolab/catalogs.json beside the presets (by default under ~/.config),
// never in a catalog or under the data folder. bin/deploy-local reads currentCatalog and recentCatalogs
// from it to snapshot every catalog before an upgrade.

enum class BackupInterval { Off, EveryExit, Daily, Weekly };

struct BackupSchedule {
    BackupInterval interval = BackupInterval::Off;
    // An absolute folder; empty only while the schedule is off.
    QString folder;
    // How many scheduled backups of a catalog to keep; 0, the default, keeps every one.
    int keep = 0;
    bool operator==(const BackupSchedule &other) const {
        return interval == other.interval && folder == other.folder && keep == other.keep;
    }
};

struct CatalogSettings {
    // Absolute paths; current is also the first recent catalog.
    QString current;
    QStringList recent;
    BackupSchedule backup;
    // When each catalog, by catalogKey, last had a scheduled backup, in UTC.
    QHash<QString, QDateTime> lastBackups;
    // Why the file couldn't be read; empty when it was read or doesn't exist yet. A file that can't be
    // read is never written over.
    QString error;
};

inline constexpr int maxRecentCatalogs = 10;
inline constexpr int maxBackupKeep = 999;

QString catalogSettingsPath();
CatalogSettings loadCatalogSettings(const QString &path);
// Writes the settings atomically, creating the folder. Returns an error, or empty on success.
QString saveCatalogSettings(const QString &path, const CatalogSettings &settings);
// A catalog path as the settings store it and Photo Lab opens it: absolute, with links resolved (the
// file's when it exists, else its folder's), so one catalog reached two ways is remembered once and
// locked by one lock file.
QString catalogKey(const QString &path);
// Makes path the current catalog, first among the recent ones, keeping at most maxRecentCatalogs.
void rememberCatalog(CatalogSettings &settings, const QString &path);

QString backupIntervalName(BackupInterval interval);
std::optional<BackupInterval> backupIntervalFromName(const QString &name);
// Off, or an absolute folder and a keep count from 0 to maxBackupKeep.
bool isValidBackupSchedule(const BackupSchedule &schedule);
// Whether a catalog last backed up at last (invalid for never) is due for a scheduled backup at now:
// every time for EveryExit, and after a day or a week for Daily and Weekly.
bool backupDue(const BackupSchedule &schedule, const QDateTime &last, const QDateTime &now);

struct ScheduledBackup {
    // The backup written, when error is empty.
    QString path;
    QString error;
    // The older scheduled backups of the catalog removed after it, when the schedule keeps a number.
    QStringList pruned;
};
// The file name every scheduled backup of catalog starts with: "photolab-<name>-<hash>-", the hash
// telling apart catalogs of the same name in other folders.
QString scheduledBackupPrefix(const QString &catalog);
// Backs catalog up into the schedule's folder as <prefix><UTC time>.sqlite3, through backupCatalog,
// the manual backup with its validation. Only after that succeeds, and only when the schedule keeps a
// number, removes this catalog's oldest scheduled backups beyond it; other files are never touched.
ScheduledBackup writeScheduledBackup(const QString &catalog, const BackupSchedule &schedule, const QDateTime &now);
