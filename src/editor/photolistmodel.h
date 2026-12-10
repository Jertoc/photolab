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

    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole, SourceRowRole, RatingRole, FlagRole, ColorLabelRole,
                KeywordsRole };
    static int folderRole() { return FolderRole; }
    QStringList folders() const;
    int rowForPath(const QString &path) const;
    // keywords, when given, holds one list per path.
    void append(const QStringList &paths, const QList<QStringList> &keywords = {});
    void replace(const QStringList &paths, const QList<Culling> &culling = {}, const QList<QStringList> &keywords = {});
    void setCulling(int row, const Culling &culling);
    // Replaces the row's keywords; a library filter with a keyword rule re-evaluates the row.
    void setKeywords(int row, const QStringList &keywords);
    // Whether the row carries every keyword in keys, which are keywordKey forms.
    bool hasKeywords(int row, const QStringList &keys) const;

signals:
    void foldersChanged();

private:
    void addPaths(const QStringList &paths, const QList<QStringList> &keywords);
    static QSet<QString> keywordKeys(const QStringList &keywords);

    QStringList m_paths;
    QList<Culling> m_culling;
    QList<QStringList> m_keywords;
    QList<QSet<QString>> m_keywordKeys;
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
    // keywords are names a photo must all carry; blank ones are dropped and repeats by keywordKey
    // removed. A keyword the catalog couldn't store leaves the filter unchanged.
    Q_INVOKABLE void setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order,
                                      const QStringList &keywords = {});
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
    // m_filter.keywords as keywordKey forms.
    QStringList m_keywordKeys;
    struct StackPosition {
        QString head;
        qsizetype offset;
        bool hidden;
    };
    QHash<QString, StackPosition> m_stacks;
    bool groupsStacks() const;
    void updateSort();
};
