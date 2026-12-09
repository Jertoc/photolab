#include "photolistmodel.h"

#include <QFileInfo>
#include <QVariant>

int PhotoListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_paths.size();
}

QVariant PhotoListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_paths.size())
        return {};
    const auto &path = m_paths[index.row()];
    if (role == NameRole || role == Qt::DisplayRole)
        return QFileInfo(path).fileName();
    if (role == PathRole)
        return path;
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"}};
}

int PhotoListModel::rowForPath(const QString &path) const {
    return m_rows.value(path, -1);
}

void PhotoListModel::append(const QStringList &paths) {
    if (paths.isEmpty())
        return;
    beginInsertRows({}, m_paths.size(), m_paths.size() + paths.size() - 1);
    addPaths(paths);
    endInsertRows();
}

void PhotoListModel::replace(const QStringList &paths) {
    beginResetModel();
    m_paths.clear();
    m_rows.clear();
    addPaths(paths);
    endResetModel();
}

void PhotoListModel::addPaths(const QStringList &paths) {
    for (const auto &path : paths) {
        m_rows.insert(path, m_paths.size());
        m_paths.append(path);
    }
}
