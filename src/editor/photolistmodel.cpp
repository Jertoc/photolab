#include "photolistmodel.h"

#include <QFileInfo>
#include <QDir>
#include <QVariant>

PhotoListModel::PhotoListModel(QObject *parent)
    : QAbstractListModel(parent), m_paths(), m_rows(), m_folderForPath() {}

int PhotoListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_paths.size();
}

// Get folder for a photo path - used by LibraryGrid view
QString PhotoListModel::folderForPath(const QString &path) const {
    if (m_folderForPath.contains(path))
        return m_folderForPath[path];
    
    // Fallback: extract from path for legacy entries without folder stored yet
    return QFileInfo(path).dir().absolutePath();
}

int PhotoListModel::folderRole() {
    return static_cast<int>(Role::FolderRole);
}

QVariant PhotoListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_paths.size())
        return {};
    
    const auto &path = m_paths[index.row()];
    if (role == NameRole || role == Qt::DisplayRole)
        return QFileInfo(path).fileName();
    if (role == PathRole)
        return path;
    if (role == FolderRole)
        return folderForPath(path);
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"}, {FolderRole, "folder"}};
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
        
        // Populate folder mapping - always compute from path for robustness
        // This ensures model stays in sync without needing external coordination
        QString folder = QFileInfo(path).dir().absolutePath();
        m_folderForPath[path] = folder;
    }
}
