#pragma once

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

    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole, SourceRowRole };
    static int folderRole() { return FolderRole; }
    QStringList folders() const;
    int rowForPath(const QString &path) const;
    void append(const QStringList &paths);
    void replace(const QStringList &paths);

signals:
    void foldersChanged();

private:
    void addPaths(const QStringList &paths);

    QStringList m_paths;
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
    Q_INVOKABLE int rowForPath(const QString &path) const;
    Q_INVOKABLE QString pathAt(int row) const;
    Q_INVOKABLE int sourceRowForPath(const QString &path) const;

signals:
    void foldersChanged();
    void folderChanged();

private:
    PhotoListModel &m_photos;
    QString m_folder;
};
