#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QStringList>

class PhotoListModel : public QAbstractListModel {
public:
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int rowForPath(const QString &path) const;
    void append(const QStringList &paths);
    void replace(const QStringList &paths);

private:
    enum Role { NameRole = Qt::UserRole + 1, PathRole };
    void addPaths(const QStringList &paths);

    QStringList m_paths;
    QHash<QString, int> m_rows;
};
