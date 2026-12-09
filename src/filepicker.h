// Adapted from Omacut (https://github.com/omacom/omacut), under the MIT license.
#pragma once

#include <QList>
#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void openPhotos() = 0;
    virtual void exportPhoto(const QUrl &suggestedUrl) = 0;

signals:
    void openSelected(const QList<QUrl> &urls);
    void exportSelected(const QUrl &url);
    void failed(const QString &message);
};
