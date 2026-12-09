#pragma once

#include "photo.h"

#include <QObject>
#include <QQuickImageProvider>
#include <QUrl>
#include <QVariantList>

class FilePicker;
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList photos READ photos NOTIFY photosChanged)
    Q_PROPERTY(int selected READ selected NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(QVariantList values READ values NOTIFY changed)
    Q_PROPERTY(int firstEffectControl READ firstEffectControl CONSTANT)
    Q_PROPERTY(QVariantList histogram READ histogram NOTIFY changed)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QRectF cropRect READ cropRect NOTIFY changed)
    Q_PROPERTY(QSize dimensions READ dimensions NOTIFY changed)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed)
    Q_PROPERTY(bool dirty READ dirty NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
public:
    explicit Backend(QObject *parent = nullptr) : QObject(parent) {}
    QVariantList photos() const;
    QVariantList values() const;
    int firstEffectControl() const { return Adjustments::Texture; }
    QVariantList histogram() const { return m_histogram; }
    QString name() const;
    QSize dimensions() const;
    QRectF cropRect() const;
    int selected() const { return m_selected; }
    int revision() const { return m_revision; }
    bool busy() const { return m_busy; }
    bool canUndo() const;
    bool canRedo() const;
    bool dirty() const;
    QImage image(const QString &id) const;
    QUrl suggestedExport() const;
    void setPicker(FilePicker *picker);
    Q_INVOKABLE void openPicker();
    Q_INVOKABLE void exportCurrent();

    Q_INVOKABLE void importPhotos(const QList<QUrl> &urls);
    Q_INVOKABLE void exportPhoto(const QUrl &url);
    Q_INVOKABLE void select(int index);
    Q_INVOKABLE int controlMinimum(int control) const;
    Q_INVOKABLE int controlMaximum(int control) const;
    Q_INVOKABLE void adjust(int control, int value);
    Q_INVOKABLE void finishAdjustment();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void reset();
    Q_INVOKABLE void rotate(bool clockwise);
    Q_INVOKABLE void applyCrop(const QRectF &rect);

signals:
    void changed();
    void photosChanged();
    void busyChanged();
    void statusChanged(int status);
    void pickerFailed(const QString &message);

private:
    struct Photo {
        QString path;
        QSize size;
        QImage original;
        QImage thumbnail;
        QList<Adjustments> history{Adjustments{}};
        int step = 0;
        Adjustments exported;
        const Adjustments &edits() const { return history[step]; }
    };
    void setBusy(bool busy);
    void refresh(bool rebuildBase = true);
    void push(const Adjustments &edits, bool rebuildBase = true);
    QList<Photo> m_photos;
    QImage m_preview;
    QImage m_fullPreview;
    QVariantList m_histogram;
    int m_selected = -1;
    int m_revision = 0;
    int m_exportSelection = -1;
    int m_activeControl = -1;
    FilePicker *m_picker = nullptr;
    bool m_busy = false;
};

class PhotoProvider : public QQuickImageProvider {
public:
    explicit PhotoProvider(const Backend &backend) : QQuickImageProvider(Image), m_backend(backend) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override {
        const QImage image = m_backend.image(id);
        if (size)
            *size = image.size();
        return image;
    }
private:
    const Backend &m_backend;
};
