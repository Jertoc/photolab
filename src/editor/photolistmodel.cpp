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
    if (role == RatingRole)
        return m_culling[index.row()].rating;
    if (role == FlagRole)
        return m_culling[index.row()].flag;
    if (role == ColorLabelRole)
        return m_culling[index.row()].label;
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"},
            {FolderRole, "folder"}, {SourceRowRole, "sourceRow"},
            {RatingRole, "rating"}, {FlagRole, "flag"}, {ColorLabelRole, "colorLabel"}};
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

void PhotoListModel::replace(const QStringList &paths, const QList<Culling> &culling) {
    beginResetModel();
    m_paths.clear();
    m_culling.clear();
    m_rows.clear();
    m_folders.clear();
    addPaths(paths);
    if (culling.size() == paths.size())
        m_culling = culling;
    endResetModel();
    emit foldersChanged();
}

void PhotoListModel::addPaths(const QStringList &paths) {
    for (const auto &path : paths) {
        m_rows.insert(path, m_paths.size());
        m_paths.append(path);
        m_culling.append(Culling{});
        m_folders.insert(QFileInfo(path).absolutePath());
    }
}

void PhotoListModel::setCulling(int row, const Culling &culling) {
    if (row < 0 || row >= m_culling.size())
        return;
    m_culling[row] = culling;
    emit dataChanged(index(row, 0), index(row, 0), {RatingRole, FlagRole, ColorLabelRole});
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
    sort(active || m_order != LibraryOrder ? 0 : -1);
}

void LibraryPhotoModel::setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order) {
    if (minimumRating < 0 || minimumRating > 5 || flag < -1 || flag > 2 ||
        label < -1 || label > 5 || order < LibraryOrder || order > RatingDescending)
        return;
    const QString term = search.trimmed();
    if (term == m_search && minimumRating == m_minimumRating && flag == m_flag &&
        label == m_label && order == m_order)
        return;
    m_search = term;
    m_minimumRating = minimumRating;
    m_flag = flag;
    m_label = label;
    m_order = static_cast<SortOrder>(order);
    invalidate();
    sort(m_albumActive || m_order != LibraryOrder ? 0 : -1);
}

bool LibraryPhotoModel::filterAcceptsRow(int sourceRow, const QModelIndex &parent) const {
    if (!QSortFilterProxyModel::filterAcceptsRow(sourceRow, parent))
        return false;
    const auto index = m_photos.index(sourceRow, 0, parent);
    if (m_albumActive && !m_albumRanks.contains(index.data(PhotoListModel::PathRole).toString()))
        return false;
    return (m_search.isEmpty() || index.data(PhotoListModel::NameRole).toString().contains(m_search, Qt::CaseInsensitive)) &&
           (m_minimumRating == 0 || index.data(PhotoListModel::RatingRole).toInt() >= m_minimumRating) &&
           (m_flag == 2 || index.data(PhotoListModel::FlagRole).toInt() == m_flag) &&
           (m_label == -1 || index.data(PhotoListModel::ColorLabelRole).toInt() == m_label);
}

bool LibraryPhotoModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    if (m_order == NewestFirst)
        return left.row() > right.row();
    if (m_order == NameAscending) {
        const int names = QString::compare(left.data(PhotoListModel::NameRole).toString(),
                                           right.data(PhotoListModel::NameRole).toString(), Qt::CaseInsensitive);
        if (names != 0)
            return names < 0;
    }
    if (m_order == RatingDescending) {
        const int leftRating = left.data(PhotoListModel::RatingRole).toInt();
        const int rightRating = right.data(PhotoListModel::RatingRole).toInt();
        if (leftRating != rightRating)
            return leftRating > rightRating;
    }
    if (m_albumActive)
        return m_albumRanks.value(left.data(PhotoListModel::PathRole).toString()) <
               m_albumRanks.value(right.data(PhotoListModel::PathRole).toString());
    return left.row() < right.row();
}
