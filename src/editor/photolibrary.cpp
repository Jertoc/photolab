#include "photolibrary.h"

#include <utility>

PhotoLibrary::PhotoLibrary() : m_model(new PhotoListModel(this)), m_libraryModel(*m_model) {}

void PhotoLibrary::replace(QList<Photo> photos, int selected) {
    ++m_generation;
    m_photos = std::move(photos);
    m_selected = selected;
    rebuildModel();
}

void PhotoLibrary::append(QList<Photo> photos) {
    QStringList paths;
    for (const auto &photo : std::as_const(photos))
        paths.append(photo.path);
    m_photos.append(std::move(photos));
    m_model->append(paths);
}

void PhotoLibrary::rebuildModel() {
    QStringList paths;
    QList<Culling> culling;
    for (const auto &photo : std::as_const(m_photos)) {
        paths.append(photo.path);
        culling.append(photo.culling);
    }
    m_model->replace(paths, culling);
}

void PhotoLibrary::setCulling(int row, const Culling &culling) {
    m_photos[row].culling = culling;
    m_model->setCulling(row, culling);
}
