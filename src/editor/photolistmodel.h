#pragma once

#include "catalog.h"

#include <QAbstractListModel>
#include <QHash>
#include <QStringList>
#include <QSet>
#include <QSortFilterProxyModel>

class PhotoListModel : public QAbstractListModel {
    Q_OBJECT
public:
    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole, SourceRowRole, RatingRole, FlagRole, ColorLabelRole };
    static int folderRole() { return FolderRole; }
    QStringList folders() const;
    int rowForPath(const QString &path) const;
    void append(const QStringList &paths);
    void replace(const QStringList &paths, const QList<Culling> &culling = {});
    void setCulling(int row, const Culling &culling);

signals:
    void foldersChanged();

private:
    void addPaths(const QStringList &paths);

    QStringList m_paths;
    QList<Culling> m_culling;
    QHash<QString, int> m_rows;
    QSet<QString> m_folders;
};

class LibraryPhotoModel : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QStringList folders READ folders NOTIFY foldersChanged)
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)

public:
    explicit LibraryPhotoModel(PhotoListModel &photos);
    QStringList folders() const;
    QString folder() const { return m_folder; }
    void setFolder(const QString &folder);
    void setAlbumPaths(bool active, const QStringList &paths);
    struct StackDisplay {
        QStringList paths;
        bool expanded;
    };
    void setStacks(const QList<StackDisplay> &stacks);
    const LibraryFilter &libraryFilter() const { return m_filter; }
    Q_INVOKABLE void setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order);
    Q_INVOKABLE int rowForPath(const QString &path) const;
    Q_INVOKABLE QString pathAt(int row) const;
    Q_INVOKABLE int sourceRowForPath(const QString &path) const;

signals:
    void foldersChanged();
    void folderChanged();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    PhotoListModel &m_photos;
    bool m_albumActive = false;
    QHash<QString, qsizetype> m_albumRanks;
    QString m_folder;
    LibraryFilter m_filter;
    struct StackPosition {
        QString head;
        qsizetype offset;
        bool hidden;
    };
    QHash<QString, StackPosition> m_stacks;
    bool groupsStacks() const;
    void updateSort();
};
