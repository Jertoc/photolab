#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QStringList>

class PhotoListModel : public QAbstractListModel {
    Q_OBJECT
public:
    explicit PhotoListModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Folder grouping support for library grid view
    static int folderRole();
    
    // Returns model row index for a given photo path (or -1 if not found)
    int rowForPath(const QString &path) const;
    void append(const QStringList &paths);
    void replace(const QStringList &paths);

private:
    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole };
    // Returns folder name for a given photo path (extracted from path if not stored)
    QString folderForPath(const QString &path) const;
    void addPaths(const QStringList &paths);

    QStringList m_paths;
    QHash<QString, int> m_rows;
    QHash<QString, QString> m_folderForPath;  // path -> folder mapping
};
