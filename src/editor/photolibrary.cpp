#include "photolibrary.h"

#include <algorithm>
#include <utility>

PhotoLibrary::PhotoLibrary() : m_model(new PhotoListModel(this)), m_libraryModel(*m_model) {}

void PhotoLibrary::replace(QList<Photo> photos, int selected) {
    ++m_generation;
    ++m_photosGeneration;
    m_photos = std::move(photos);
    m_selected = selected;
    rebuildModel();
}

void PhotoLibrary::replaceFromCatalog(const CatalogContents &catalog) {
    QList<Photo> photos;
    int selected = -1;
    for (const auto &record : catalog.photos) {
        Photo photo;
        photo.path = record.path;
        photo.id = record.id;
        photo.size = record.size;
        photo.pngExifOrientation = record.pngExifOrientation;
        photo.culling = record.culling;
        if (record.history) {
            photo.history = record.history->steps;
            photo.step = record.history->step;
        } else {
            photo.history = {record.edits};
        }
        photo.snapshots = record.snapshots.value_or(QList<CatalogSnapshot>{});
        photo.copyOf = record.copyOf;
        photo.versionName = record.versionName;
        photo.metadata = record.metadata.value_or(PhotoMetadata{});
        photo.source = record.source;
        photo.masksUnknown = record.masksUnknown;
        if (record.masksUnknown)
            qWarning("Photo %s has masks from a newer Photo Lab, which this build keeps as they are but can't show or edit.",
                     qPrintable(record.id));
        if (record.retouchUnknown)
            qWarning("Photo %s has heal or clone spots from a newer Photo Lab, which this build keeps as they are but "
                     "can't show or edit.",
                     qPrintable(record.id));
        if (record.id == catalog.selection)
            selected = int(photos.size());
        photos.append(std::move(photo));
    }
    if (!photos.isEmpty() && selected < 0)
        selected = 0;
    m_keywordTree = catalog.keywordTree;
    m_keywordSets = catalog.keywordSets;
    replace(std::move(photos), selected);
}

QHash<QString, QStringList> PhotoLibrary::keywordSynonyms() const {
    QHash<QString, QStringList> synonyms;
    for (const auto &keyword : m_keywordTree) {
        if (!keyword.synonyms.isEmpty())
            synonyms.insert(keywordKey(keyword.path), keyword.synonyms);
    }
    return synonyms;
}

void PhotoLibrary::removeAt(int row) {
    if (!contains(row))
        return;
    ++m_generation;
    m_photos.removeAt(row);
    if (m_selected == row)
        m_selected = -1;
    else if (m_selected > row)
        --m_selected;
    rebuildModel();
}

void PhotoLibrary::insertAt(const QList<std::pair<int, Photo>> &photos) {
    if (photos.isEmpty())
        return;
    ++m_generation;
    for (const auto &[row, photo] : photos) {
        const int at = std::clamp(row, 0, int(m_photos.size()));
        m_photos.insert(at, photo);
        if (m_selected >= at)
            ++m_selected;
    }
    rebuildModel();
}

void PhotoLibrary::append(QList<Photo> photos) {
    QList<PhotoListModel::Entry> entries;
    QList<QStringList> keywords;
    QList<std::pair<int, Culling>> culled;
    const int start = m_photos.size();
    for (const auto &photo : std::as_const(photos)) {
        // A new row starts unculled in the model; a virtual copy brings its original's culling.
        if (photo.culling.rating || photo.culling.flag || photo.culling.label)
            culled.append({start + int(entries.size()), photo.culling});
        entries.append({photo.key(), photo.path, photo.versionName, facts(photo)});
        keywords.append(photo.metadata.keywords);
    }
    m_photos.append(std::move(photos));
    m_model->append(entries, keywords);
    for (const auto &[row, culling] : std::as_const(culled))
        m_model->setCulling(row, culling);
}

void PhotoLibrary::rebuildModel() {
    QList<PhotoListModel::Entry> entries;
    QList<Culling> culling;
    QList<QStringList> keywords;
    for (const auto &photo : std::as_const(m_photos)) {
        entries.append({photo.key(), photo.path, photo.versionName, facts(photo)});
        culling.append(photo.culling);
        keywords.append(photo.metadata.keywords);
    }
    m_model->replace(entries, culling, keywords);
}

void PhotoLibrary::setCulling(int row, const Culling &culling) {
    m_photos[row].culling = culling;
    m_model->setCulling(row, culling);
}

void PhotoLibrary::setKeywords(int row, const QStringList &keywords) {
    m_photos[row].metadata.keywords = keywords;
    m_model->setKeywords(row, keywords);
}

LibraryPhotoFacts PhotoLibrary::facts(const Photo &photo) {
    static const Adjustments unedited;
    return {photo.source, photo.metadata.captureOverride, !(photo.edits() == unedited)};
}

void PhotoLibrary::refreshFacts(int row) {
    if (contains(row))
        m_model->setFacts(row, facts(m_photos[row]));
}

void PhotoLibrary::refreshFacts() {
    for (int row = 0; row < count(); ++row)
        refreshFacts(row);
}
