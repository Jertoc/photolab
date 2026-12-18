#pragma once

#include "catalog.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

class PhotoLibrary;

// Albums, the Quick Collection, smart collections, stacks, and per-photo culling for the library's
// photos. It applies the active collection and the stacks to the library model. It never writes the
// catalog itself: writes are refused unless writable allows them, and changed albums or a changed
// photo are handed to albumsDirty or photoChanged, which queue the save.
class CollectionsController : public QObject {
    Q_OBJECT
public:
    struct Callbacks {
        // Whether the catalog may be written now.
        std::function<bool()> writable;
        // Whether a catalog transfer is running; stacks can't be expanded or collapsed meanwhile.
        std::function<bool()> transferActive;
        // Queues an album save after the albums changed, before albumsChanged.
        std::function<void()> albumsDirty;
        // Queues a photo's save after its culling changed, before photoCullingChanged.
        std::function<void(int row)> photoChanged;
        // Queues a save of the custom orders after a drag changed them (issue #234).
        std::function<void()> ordersDirty;
    };

    CollectionsController(PhotoLibrary &library, Callbacks callbacks);

    const QList<CatalogAlbum> &albumList() const { return m_albums; }
    // The albums and smart collections for QML, without stacks.
    QVariantList albums() const;
    QString activeAlbum() const { return m_activeAlbum; }

    // Takes a new catalog's albums: leaves any smart collection's filter, clears the active
    // collection and the expanded stacks, and applies the now empty album filter. Emits nothing;
    // the caller refreshes the stacks once the photos are in place.
    void replaceAlbums(const QList<CatalogAlbum> &albums);

    void selectAlbum(const QString &id);
    void createAlbum(const QString &name);
    // Saves the current library filter as a smart collection. Refuses a filter without conditions.
    void createSmartCollection(const QString &name);
    bool canCreateStack(const QStringList &keys) const;
    // Returns the cover's path, or an empty string when no stack was made.
    QString createStack(const QStringList &keys);
    // Takes a removed photo (a virtual copy, issue #16) out of every album and stack, and out of the
    // custom orders; a stack left with one photo is dissolved. Queues the album save.
    void forgetPhoto(const QString &id);
    // forgetPhoto for many photos, refreshing the orders and albums once (issue #244).
    void forgetPhotos(const QSet<QString> &ids);
    // Puts photos back in the albums and stacks they were in, given the albums and custom orders as they
    // were before they were removed (issue #232): in each album still here at their old places, and a
    // stack dissolved since is made again from its photos the library holds that are in no other stack,
    // when at least two. In each custom order a photo goes back after the nearest photo before it that
    // the order still holds, or first (issue #234). Queues the order and album saves.
    void restorePhotos(const QList<CatalogAlbum> &before, const CatalogOrders &orders, const QSet<QString> &ids);
    QVariantMap photoStack(int row) const;
    void toggleStack(const QString &id);
    void unstack(const QString &id);
    void addPhotoToAlbum(const QString &id, int row);
    void removePhotoFromAlbum(const QString &id, int row);
    void toggleQuickCollection(int row);

    QVariantMap photoCulling(int row) const;
    void setPhotoCulling(int row, int rating, int flag, int label);

    // Applies the active manual album's photos to the library model.
    void refreshAlbumFilter();
    // Applies the stacks to the library model; a smart collection shows none.
    void refreshStacks();

    // The custom orders of All Photos and the folders (issue #234), as a new catalog's, and as changed.
    const CatalogOrders &orders() const { return m_orders; }
    void replaceOrders(const CatalogOrders &orders);
    // Applies the custom orders to the library model, after the photos changed.
    void refreshOrders();
    // Moves the photo with key to row of the library as shown, in the view's custom order (issue #234):
    // a manual album's own order, a folder's, or All Photos' (which smart collections show too). Only
    // the shown photos move, among the places they hold, so photos a filter hides keep theirs. Saves the
    // order. Returns "" when moved or already there; otherwise, changing nothing, "readOnly", "order"
    // (the view isn't in its custom order: Custom order, or Library order in a manual album), or
    // "missing" (no such photo shown, or a row outside the view).
    QString movePhoto(const QString &key, int row);

signals:
    void albumsChanged();
    void photoCullingChanged(int row);

private:
    const CatalogAlbum *findAlbum(const QString &id) const;
    CatalogAlbum *findAlbum(const QString &id);
    void setAlbumMembership(const QString &id, int row, bool included);
    // Ids of the photos with these keys (PhotoLibrary::Photo::key) in library order, or none if any is unknown or already stacked.
    QStringList stackPhotoIds(const QStringList &keys) const;
    void queueAlbumSave();
    // Shows the smart collection's rule in the library model, or no photo for an unsupported one.
    void applyRule(const CatalogAlbum *collection);

    PhotoLibrary &m_library;
    Callbacks m_callbacks;
    CatalogOrders m_orders;
    QList<CatalogAlbum> m_albums;
    QString m_activeAlbum;
    QSet<QString> m_expandedStacks;
};
