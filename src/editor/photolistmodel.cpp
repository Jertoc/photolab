#include "photolistmodel.h"

#include <QRegularExpression>
#include <QFileInfo>
#include <QVariant>
#include <utility>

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
    if (role == FolderRole)
        return QFileInfo(path).absolutePath();
    if (role == SourceRowRole)
        return index.row();
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"},
            {FolderRole, "folder"}, {SourceRowRole, "sourceRow"}};
}

int PhotoListModel::rowForPath(const QString &path) const {
    return m_rows.value(path, -1);
}

void PhotoListModel::append(const QStringList &paths) {
    if (paths.isEmpty())
        return;
    const auto previousFolderCount = m_folders.size();
    beginInsertRows({}, m_paths.size(), m_paths.size() + paths.size() - 1);
    addPaths(paths);
    endInsertRows();
    if (m_folders.size() != previousFolderCount)
        emit foldersChanged();
}

void PhotoListModel::replace(const QStringList &paths) {
    beginResetModel();
    m_paths.clear();
    m_rows.clear();
    m_folders.clear();
    addPaths(paths);
    endResetModel();
    emit foldersChanged();
}

void PhotoListModel::addPaths(const QStringList &paths) {
    for (const auto &path : paths) {
        m_rows.insert(path, m_paths.size());
        m_paths.append(path);
        m_folders.insert(QFileInfo(path).absolutePath());
    }
}

QStringList PhotoListModel::folders() const {
    QStringList result = m_folders.values();
    result.sort();
    return result;
}

LibraryPhotoModel::LibraryPhotoModel(PhotoListModel &photos) : m_photos(photos) {
    setFilterRole(PhotoListModel::FolderRole);
    setSourceModel(&photos);
    connect(&photos, &PhotoListModel::foldersChanged, this, [this] {
        if (!m_folder.isEmpty() && !folders().contains(m_folder))
            setFolder({});
        emit foldersChanged();
    });
}

QStringList LibraryPhotoModel::folders() const {
    return m_photos.folders();
}

void LibraryPhotoModel::setFolder(const QString &folder) {
    if (folder == m_folder)
        return;
    m_folder = folder;
    const QString pattern = folder.isEmpty() ? QString()
        : QRegularExpression::anchoredPattern(QRegularExpression::escape(folder));
    setFilterRegularExpression(pattern);
    emit folderChanged();
}

int LibraryPhotoModel::rowForPath(const QString &path) const {
    const int sourceRow = sourceRowForPath(path);
    return sourceRow < 0 ? -1 : mapFromSource(m_photos.index(sourceRow, 0)).row();
}

QString LibraryPhotoModel::pathAt(int row) const {
    return data(index(row, 0), PhotoListModel::PathRole).toString();
}

int LibraryPhotoModel::sourceRowForPath(const QString &path) const {
    return m_photos.rowForPath(path);
}


void LibraryPhotoModel::setAlbumPaths(bool active, const QStringList &paths) {
    QHash<QString, qsizetype> ranks;
    for (qsizetype index = 0; index < paths.size(); ++index)
        ranks.insert(paths[index], index);
    if (m_albumActive == active && m_albumRanks == ranks)
        return;
    m_albumActive = active;
    m_albumRanks = std::move(ranks);
    invalidate();
    sort(active ? 0 : -1);
}

bool LibraryPhotoModel::filterAcceptsRow(int sourceRow, const QModelIndex &parent) const {
    if (!QSortFilterProxyModel::filterAcceptsRow(sourceRow, parent))
        return false;
    return !m_albumActive ||
        m_albumRanks.contains(m_photos.index(sourceRow, 0, parent).data(PhotoListModel::PathRole).toString());
}

bool LibraryPhotoModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    return m_albumRanks.value(left.data(PhotoListModel::PathRole).toString()) <
           m_albumRanks.value(right.data(PhotoListModel::PathRole).toString());
}
