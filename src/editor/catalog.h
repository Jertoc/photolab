#pragma once

#include "imaging/adjustments.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <optional>
#include <memory>

class QLockFile;

struct Culling {
    int rating = 0;
    int flag = 0;
    int label = 0;
};

struct CatalogPhoto {
    QString id;
    QString path;
    QSize size;
    Adjustments edits;
    QString folder;
    Culling culling{};
};

inline const QString QuickCollectionId = QStringLiteral("quick-collection");

struct LibraryFilter {
    enum Order { LibraryOrder, NewestFirst, NameAscending, RatingDescending };

    QString search;
    int minimumRating = 0;
    int flag = 2;
    int label = -1;
    int order = LibraryOrder;

    bool isValid() const {
        return minimumRating >= 0 && minimumRating <= 5 && flag >= -1 && flag <= 2 &&
               label >= -1 && label <= 5 && order >= LibraryOrder && order <= RatingDescending;
    }
    // Whether the filter excludes any photo. The order alone is not a condition.
    bool hasConditions() const {
        return !search.trimmed().isEmpty() || minimumRating > 0 || flag != 2 || label != -1;
    }
};

struct CatalogAlbum {
    enum Kind { Manual, Smart, Stack };
    QString id;
    QString name;
    QStringList photoIds;
    Kind kind = Manual;
    LibraryFilter filter{};
};

struct CatalogContents {
    QList<CatalogPhoto> photos;
    QList<CatalogAlbum> albums;
    QString selection;
    QString error;
    std::shared_ptr<QLockFile> lock;
};

struct CatalogRestore {
    CatalogContents catalog;
    QString recoveryPath;
    QString error;
};

// The schema this build reads and writes; older catalogs migrate up to it.
int catalogSchemaVersion();
CatalogContents loadCatalog(const QString &path);
QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection,
                    const std::optional<QList<CatalogAlbum>> &albums = std::nullopt);
QString relinkCatalogPhoto(const QString &catalog, const QString &id,
                           const QString &previousPath, const QString &newPath);
QString backupCatalog(const QString &path, const QString &destination);
CatalogRestore restoreCatalog(const QString &path, const QString &source, bool currentReadable);
