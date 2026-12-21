#include "collections.h"

#include "photolibrary.h"

#include <QFileInfo>
#include <QHash>
#include <QUuid>
#include <algorithm>
#include <list>
#include <utility>

CollectionsController::CollectionsController(PhotoLibrary &library, Callbacks callbacks)
    : m_library(library), m_callbacks(std::move(callbacks)) {}

QVariantList CollectionsController::albums() const {
    QVariantList result;
    for (const auto &album : m_albums) {
        if (album.kind == CatalogAlbum::Stack)
            continue;
        const auto &filter = album.filter;
        const auto number = [](const auto &value) { return value ? QVariant(double(*value)) : QVariant(); };
        const auto date = [](const QDate &value) { return value.isValid() ? value.toString(Qt::ISODate) : QString(); };
        result.append(QVariantMap{{"id", album.id}, {"name", album.name},
                                  {"quick", album.id == QuickCollectionId}, {"smart", album.kind == CatalogAlbum::Smart},
                                  {"search", filter.search}, {"rating", filter.minimumRating},
                                  {"flag", filter.flag}, {"label", filter.label}, {"order", filter.order},
                                  {"keywords", filter.keywords},
                                  // Issue #234's conditions, and whether the rule is from a newer build.
                                  {"unsupported", album.ruleUnsupported}, {"camera", filter.camera},
                                  {"lens", filter.lens}, {"isoMin", number(filter.iso.minimum)},
                                  {"isoMax", number(filter.iso.maximum)},
                                  {"focalMin", number(filter.focalLength.minimum)},
                                  {"focalMax", number(filter.focalLength.maximum)},
                                  {"apertureMin", number(filter.aperture.minimum)},
                                  {"apertureMax", number(filter.aperture.maximum)},
                                  {"capturedFrom", date(filter.capturedFrom)}, {"capturedTo", date(filter.capturedTo)},
                                  {"fileTypes", filter.fileTypes}, {"edited", filter.edited}});
    }
    return result;
}

void CollectionsController::applyRule(const CatalogAlbum *collection) {
    const bool smart = collection && collection->kind == CatalogAlbum::Smart;
    m_library.libraryModel().setFilter(smart ? collection->filter : LibraryFilter{});
    m_library.libraryModel().setRuleUnsupported(smart && collection->ruleUnsupported);
}

void CollectionsController::replaceOrders(const CatalogOrders &orders) {
    m_orders = orders;
    refreshOrders();
}

void CollectionsController::refreshOrders() {
    QHash<QString, QString> keysById;
    for (const auto &photo : m_library.photos())
        keysById.insert(photo.id, photo.key());
    const auto keys = [&](const QStringList &ids) {
        QStringList result;
        for (const auto &id : ids)
            if (const auto key = keysById.constFind(id); key != keysById.cend())
                result.append(*key);
        return result;
    };
    m_library.libraryModel().setCustomOrders(keys(m_orders.library), keys(m_orders.folders));
}

QString CollectionsController::movePhoto(const QString &key, int row) {
    if (!m_callbacks.writable())
        return QStringLiteral("readOnly");
    auto &model = m_library.libraryModel();
    auto *album = findAlbum(m_activeAlbum);
    const bool manual = album && album->kind == CatalogAlbum::Manual;
    const int order = model.libraryFilter().order;
    if ((order != LibraryFilter::CustomOrder && !(manual && order == LibraryFilter::LibraryOrder)) ||
        model.ruleUnsupported())
        return QStringLiteral("order");
    QStringList shown = model.shownKeys();
    const qsizetype from = shown.indexOf(key);
    if (from < 0 || row < 0 || row >= shown.size())
        return QStringLiteral("missing");
    if (from == row)
        return {};
    shown.move(from, row);
    QStringList shownIds;
    for (const auto &shownKey : std::as_const(shown)) {
        const int libraryRow = m_library.rowForKey(shownKey);
        if (!m_library.contains(libraryRow) || m_library.photo(libraryRow).id.isEmpty())
            return QStringLiteral("missing");
        shownIds.append(m_library.photo(libraryRow).id);
    }
    QStringList &list = manual ? album->photoIds : model.folder().isEmpty() ? m_orders.library : m_orders.folders;
    // Photos without a place follow the placed ones in library order, as the view shows them; give
    // them places first, so the order shown is the list's.
    if (!manual) {
        const QSet<QString> placed(list.cbegin(), list.cend());
        for (const auto &photo : m_library.photos())
            if (!placed.contains(photo.id))
                list.append(photo.id);
    }
    // The shown photos take the places they held, in their new order. Each id's first place, looked up
    // once rather than searched for per photo (issue #244).
    QHash<QString, qsizetype> placeOf;
    placeOf.reserve(list.size());
    for (qsizetype index = list.size() - 1; index >= 0; --index)
        placeOf.insert(list[index], index);
    QList<qsizetype> places;
    for (const auto &id : std::as_const(shownIds))
        places.append(placeOf.value(id, -1));
    std::sort(places.begin(), places.end());
    if (places.contains(-1))
        return QStringLiteral("missing");
    for (qsizetype index = 0; index < places.size(); ++index)
        list[places[index]] = shownIds[index];
    if (manual) {
        refreshAlbumFilter();
        queueAlbumSave();
    } else {
        refreshOrders();
        if (m_callbacks.ordersDirty)
            m_callbacks.ordersDirty();
    }
    return {};
}

const CatalogAlbum *CollectionsController::findAlbum(const QString &id) const {
    const auto album = std::find_if(m_albums.cbegin(), m_albums.cend(), [&](const CatalogAlbum &entry) {
        return entry.id == id;
    });
    return album == m_albums.cend() ? nullptr : &*album;
}

CatalogAlbum *CollectionsController::findAlbum(const QString &id) {
    return const_cast<CatalogAlbum *>(std::as_const(*this).findAlbum(id));
}

void CollectionsController::replaceAlbums(const QList<CatalogAlbum> &albums) {
    const auto *previousCollection = findAlbum(m_activeAlbum);
    if (previousCollection && previousCollection->kind == CatalogAlbum::Smart)
        applyRule(nullptr);
    m_albums = albums;
    m_expandedStacks.clear();
    m_activeAlbum.clear();
    refreshAlbumFilter();
}

void CollectionsController::selectAlbum(const QString &id) {
    const auto *collection = findAlbum(id);
    if (id == m_activeAlbum || (!id.isEmpty() && (!collection || collection->kind == CatalogAlbum::Stack)))
        return;
    const auto *previous = findAlbum(m_activeAlbum);
    const bool wasSmart = previous && previous->kind == CatalogAlbum::Smart;
    const bool isSmart = collection && collection->kind == CatalogAlbum::Smart;
    m_activeAlbum = id;
    if (!id.isEmpty())
        m_library.libraryModel().setFolder({});
    if (isSmart || wasSmart)
        applyRule(isSmart ? collection : nullptr);
    refreshAlbumFilter();
    refreshStacks();
    emit albumsChanged();
}

void CollectionsController::createAlbum(const QString &name) {
    const QString title = name.trimmed();
    if (!m_callbacks.writable() || title.isEmpty())
        return;
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces), title, {}});
    queueAlbumSave();
}

void CollectionsController::createSmartCollection(const QString &name) {
    const QString title = name.trimmed();
    const LibraryFilter rule = m_library.libraryModel().libraryFilter();
    // A rule without conditions would only be another name for all photos.
    if (!m_callbacks.writable() || title.isEmpty() || !rule.hasConditions())
        return;
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces), title, {},
                                CatalogAlbum::Smart, rule});
    queueAlbumSave();
}

QStringList CollectionsController::stackPhotoIds(const QStringList &keys) const {
    QStringList ids;
    QSet<QString> used;
    for (const auto &album : m_albums) {
        if (album.kind == CatalogAlbum::Stack)
            used.unite(QSet<QString>(album.photoIds.cbegin(), album.photoIds.cend()));
    }
    QList<int> rows;
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (row < 0 || used.contains(m_library.photo(row).id))
            return {};
        rows.append(row);
        used.insert(m_library.photo(row).id);
    }
    // Stacks keep library order, so the earliest photo is the cover regardless of mark order.
    std::sort(rows.begin(), rows.end());
    for (const int row : rows)
        ids.append(m_library.photo(row).id);
    return ids;
}

void CollectionsController::forgetPhoto(const QString &id) {
    forgetPhotos({id});
}

void CollectionsController::forgetPhotos(const QSet<QString> &ids) {
    if (ids.isEmpty())
        return;
    const auto going = [&ids](const QString &id) { return ids.contains(id); };
    // The catalog drops their custom places with them (the references cascade).
    const qsizetype placed = m_orders.library.removeIf(going) + m_orders.folders.removeIf(going);
    if (placed > 0)
        refreshOrders();
    bool changed = false;
    for (auto &album : m_albums)
        changed |= album.photoIds.removeIf(going) > 0;
    if (!changed)
        return;
    m_albums.removeIf([](const CatalogAlbum &album) {
        return album.kind == CatalogAlbum::Stack && album.photoIds.size() < 2;
    });
    refreshAlbumFilter();
    refreshStacks();
    queueAlbumSave();
}

namespace {
// Puts the ids back in list that before held: each after the nearest photo before it there that list
// holds now, or first, so photos dragged since keep their new order. Returns whether any came back.
bool restorePlaces(QStringList &list, const QStringList &before, const QSet<QString> &ids) {
    std::list<QString> order(list.cbegin(), list.cend());
    QHash<QString, std::list<QString>::iterator> first;
    for (auto it = order.begin(); it != order.end(); ++it)
        if (!first.contains(*it))
            first.insert(*it, it);

    // Keep the insertion point after the last old neighbour still present, including
    // photos just restored. Repeated neighbours always refer to their first occurrence.
    auto at = order.begin();
    bool changed = false;
    for (const auto &id : before) {
        if (const auto found = first.constFind(id); found != first.cend()) {
            at = std::next(found.value());
        } else if (ids.contains(id)) {
            first.insert(id, order.insert(at, id));
            changed = true;
        }
    }
    if (changed)
        list = QStringList(order.begin(), order.end());
    return changed;
}
}

void CollectionsController::restorePhotos(const QList<CatalogAlbum> &before, const CatalogOrders &orders,
                                          const QSet<QString> &ids) {
    // The custom orders first, so the save that puts the photos back writes their places too.
    const bool library = restorePlaces(m_orders.library, orders.library, ids);
    const bool folders = restorePlaces(m_orders.folders, orders.folders, ids);
    if (library || folders) {
        refreshOrders();
        if (m_callbacks.ordersDirty)
            m_callbacks.ordersDirty();
    }
    bool changed = false;
    QSet<QString> stacked;
    for (const auto &album : std::as_const(m_albums))
        if (album.kind == CatalogAlbum::Stack)
            stacked.unite(QSet<QString>(album.photoIds.cbegin(), album.photoIds.cend()));
    for (const auto &previous : before) {
        if (std::none_of(previous.photoIds.cbegin(), previous.photoIds.cend(),
                         [&](const QString &id) { return ids.contains(id); }))
            continue;
        if (auto *album = findAlbum(previous.id)) {
            for (qsizetype place = 0; place < previous.photoIds.size(); ++place) {
                const QString &id = previous.photoIds[place];
                if (!ids.contains(id) || album->photoIds.contains(id) ||
                    (album->kind == CatalogAlbum::Stack && stacked.contains(id)))
                    continue;
                album->photoIds.insert(std::min(place, album->photoIds.size()), id);
                if (album->kind == CatalogAlbum::Stack)
                    stacked.insert(id);
                changed = true;
            }
        } else if (previous.kind == CatalogAlbum::Stack) {
            QStringList members;
            for (const auto &id : previous.photoIds)
                if (m_library.rowForKey(id) >= 0 && !stacked.contains(id))
                    members.append(id);
            if (members.size() < 2)
                continue;
            m_albums.append(CatalogAlbum{previous.id, previous.name, members, CatalogAlbum::Stack});
            stacked.unite(QSet<QString>(members.cbegin(), members.cend()));
            changed = true;
        }
    }
    if (!changed)
        return;
    refreshAlbumFilter();
    refreshStacks();
    queueAlbumSave();
}

bool CollectionsController::canCreateStack(const QStringList &keys) const {
    return keys.size() >= 2 && m_callbacks.writable() && stackPhotoIds(keys).size() >= 2;
}

QString CollectionsController::createStack(const QStringList &keys) {
    if (!m_callbacks.writable())
        return {};
    const QStringList ids = stackPhotoIds(keys);
    if (ids.size() < 2)
        return {};
    const auto &photos = m_library.photos();
    const auto cover = std::find_if(photos.cbegin(), photos.cend(), [&](const PhotoLibrary::Photo &photo) {
        return photo.id == ids.first();
    });
    m_albums.append(CatalogAlbum{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                QFileInfo(cover->path).fileName(), ids, CatalogAlbum::Stack});
    // The library shows the stack before the save is queued.
    refreshStacks();
    queueAlbumSave();
    return cover->key();
}

QVariantMap CollectionsController::photoStack(int row) const {
    if (!m_library.contains(row))
        return {};
    const auto &photos = m_library.photos();
    for (const auto &stack : m_albums) {
        if (stack.kind != CatalogAlbum::Stack || !stack.photoIds.contains(m_library.photo(row).id))
            continue;
        const auto cover = std::find_if(photos.cbegin(), photos.cend(), [&](const PhotoLibrary::Photo &photo) {
            return photo.id == stack.photoIds.first();
        });
        return {{"id", stack.id}, {"size", stack.photoIds.size()},
                {"expanded", m_expandedStacks.contains(stack.id)},
                {"cover", cover == photos.cend() ? QString{} : cover->key()}};
    }
    return {};
}

void CollectionsController::toggleStack(const QString &id) {
    const auto *stack = findAlbum(id);
    if (!stack || stack->kind != CatalogAlbum::Stack || m_callbacks.transferActive())
        return;
    if (!m_expandedStacks.remove(id))
        m_expandedStacks.insert(id);
    refreshStacks();
    emit albumsChanged();
}

void CollectionsController::unstack(const QString &id) {
    const auto *stack = findAlbum(id);
    if (!m_callbacks.writable() || !stack || stack->kind != CatalogAlbum::Stack)
        return;
    m_albums.removeIf([&](const CatalogAlbum &album) { return album.id == id; });
    m_expandedStacks.remove(id);
    refreshStacks();
    queueAlbumSave();
}

void CollectionsController::addPhotoToAlbum(const QString &id, int row) {
    setAlbumMembership(id, row, true);
}

void CollectionsController::removePhotoFromAlbum(const QString &id, int row) {
    setAlbumMembership(id, row, false);
}

void CollectionsController::toggleQuickCollection(int row) {
    const auto *album = findAlbum(QuickCollectionId);
    if (album && m_library.contains(row))
        setAlbumMembership(QuickCollectionId, row, !album->photoIds.contains(m_library.photo(row).id));
}

void CollectionsController::setAlbumMembership(const QString &id, int row, bool included) {
    if (!m_callbacks.writable() || !m_library.contains(row))
        return;
    auto *album = findAlbum(id);
    if (!album || album->kind != CatalogAlbum::Manual || album->photoIds.contains(m_library.photo(row).id) == included)
        return;
    if (included)
        album->photoIds.append(m_library.photo(row).id);
    else
        album->photoIds.removeOne(m_library.photo(row).id);
    if (id == m_activeAlbum)
        refreshAlbumFilter();
    queueAlbumSave();
}

void CollectionsController::refreshAlbumFilter() {
    const auto *album = findAlbum(m_activeAlbum);
    if (!album || album->kind != CatalogAlbum::Manual) {
        m_library.libraryModel().setAlbumKeys(false, {});
        return;
    }
    QHash<QString, QString> keysById;
    for (const auto &photo : m_library.photos())
        keysById.insert(photo.id, photo.key());
    QStringList keys;
    for (const auto &id : album->photoIds)
        keys.append(keysById.value(id));
    m_library.libraryModel().setAlbumKeys(true, keys);
}

void CollectionsController::refreshStacks() {
    const auto *collection = findAlbum(m_activeAlbum);
    if (collection && collection->kind == CatalogAlbum::Smart) {
        m_library.libraryModel().setStacks({});
        return;
    }
    QList<LibraryPhotoModel::StackDisplay> stacks;
    QHash<QString, QString> keysById;
    for (const auto &photo : m_library.photos())
        keysById.insert(photo.id, photo.key());
    for (const auto &album : m_albums) {
        if (album.kind != CatalogAlbum::Stack)
            continue;
        QStringList keys;
        for (const auto &id : album.photoIds)
            keys.append(keysById.value(id));
        stacks.append(LibraryPhotoModel::StackDisplay{std::move(keys), m_expandedStacks.contains(album.id)});
    }
    m_library.libraryModel().setStacks(stacks);
}

void CollectionsController::queueAlbumSave() {
    // The facade marks the albums dirty and queues the save, which emits catalogAvailabilityChanged
    // and catalogChanged before albumsChanged.
    m_callbacks.albumsDirty();
    emit albumsChanged();
}

QVariantMap CollectionsController::photoCulling(int row) const {
    if (!m_library.contains(row))
        return {};
    const auto &culling = m_library.photo(row).culling;
    return {{"rating", culling.rating}, {"flag", culling.flag}, {"label", culling.label}};
}

void CollectionsController::setPhotoCulling(int row, int rating, int flag, int label) {
    if (!m_callbacks.writable() || !m_library.contains(row) ||
        rating < 0 || rating > 5 || flag < -1 || flag > 1 || label < 0 || label > 5)
        return;
    const auto &photo = m_library.photo(row);
    if (photo.culling.rating == rating && photo.culling.flag == flag && photo.culling.label == label)
        return;
    m_library.setCulling(row, {rating, flag, label});
    m_callbacks.photoChanged(row);
    emit photoCullingChanged(row);
}
