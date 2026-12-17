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

    // KeyRole ("photoKey") identifies a photo: its catalog id, or its path without a catalog. Two
    // photos can share a file (issue #16), so PathRole is for the file, never for identity.
    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole, SourceRowRole, RatingRole, FlagRole, ColorLabelRole,
                KeywordsRole, KeyRole };
    static int folderRole() { return FolderRole; }
    // The folders holding photos, and those created this session (issue #232), sorted.
    QStringList folders() const;
    // Lists a folder created this session, which holds no photo yet, until clearCreatedFolders.
    void addCreatedFolder(const QString &folder);
    // A created folder, or one inside it, renamed or moved from from to to on disk.
    void moveCreatedFolders(const QString &from, const QString &to);
    // Forgets the created folders, for a new catalog.
    void clearCreatedFolders();
    int rowForKey(const QString &key) const;
    // The first row whose photo is this file, for checks on the file itself.
    int rowForPath(const QString &path) const;
    struct Entry {
        QString key;
        QString path;
        // A virtual copy's version name, shown after the file name (issue #16).
        QString versionName = {};
    };
    // keywords, when given, holds one list per entry.
    void append(const QList<Entry> &entries, const QList<QStringList> &keywords = {});
    void replace(const QList<Entry> &entries, const QList<Culling> &culling = {}, const QList<QStringList> &keywords = {});
    void setCulling(int row, const Culling &culling);
    // Replaces the row's keywords; a library filter with a keyword rule re-evaluates the row.
    void setKeywords(int row, const QStringList &keywords);
    // Whether the row carries every keyword in keys, which are keywordKey forms of keyword paths: a
    // keyword or any of its children, at any depth (see keywordMatchKeys).
    bool hasKeywords(int row, const QStringList &keys) const;

signals:
    void foldersChanged();

private:
    void addEntries(const QList<Entry> &entries, const QList<QStringList> &keywords);
    static QSet<QString> keywordKeys(const QStringList &keywords);

    QStringList m_keys;
    QStringList m_paths;
    QStringList m_versionNames;
    QList<Culling> m_culling;
    QList<QStringList> m_keywords;
    QList<QSet<QString>> m_keywordKeys;
    QHash<QString, int> m_rows;
    QHash<QString, int> m_pathRows;
    QSet<QString> m_folders;
    QSet<QString> m_createdFolders;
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
    // keys are photo keys (KeyRole), in the album's order.
    void setAlbumKeys(bool active, const QStringList &keys);
    struct StackDisplay {
        QStringList keys;
        bool expanded;
    };
    void setStacks(const QList<StackDisplay> &stacks);
    const LibraryFilter &libraryFilter() const { return m_filter; }
    // keywords are names a photo must all carry; blank ones are dropped and repeats by keywordKey
    // removed. A keyword the catalog couldn't store leaves the filter unchanged.
    Q_INVOKABLE void setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order,
                                      const QStringList &keywords = {});
    Q_INVOKABLE int rowForKey(const QString &key) const;
    Q_INVOKABLE QString keyAt(int row) const;
    // The row's file, which other photos may share; for identity use keyAt.
    Q_INVOKABLE QString pathAt(int row) const;
    Q_INVOKABLE int sourceRowForKey(const QString &key) const;
    // The photo's name as the library shows it, or empty for an unknown key.
    Q_INVOKABLE QString nameForKey(const QString &key) const;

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
