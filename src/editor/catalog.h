#pragma once

#include "imaging/adjustments.h"

#include <QList>
#include <QString>
#include <memory>

class QLockFile;

struct CatalogPhoto {
    QString id;
    QString path;
    QSize size;
    Adjustments edits;
};

struct CatalogContents {
    QList<CatalogPhoto> photos;
    QString selection;
    QString error;
    std::shared_ptr<QLockFile> lock;
};

CatalogContents loadCatalog(const QString &path);
QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection);
