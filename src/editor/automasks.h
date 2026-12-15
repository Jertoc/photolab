#pragma once

#include "imaging/automask.h"

#include <QFutureWatcher>
#include <QObject>
#include <QString>

#include <memory>
#include <vector>

class EditSession;
class PhotoLibrary;

// Automatic selections (issue #23) for the editor: the model file the user chose, checked against
// automask::knownModels(), and one selection at a time run off the UI thread on the open photo. A
// selection that finishes on the same photo becomes a mask (or a part of the mask it was asked for)
// in one undo step; one canceled, failed, or finished after the photo or mask went away changes
// nothing. The model's path is kept in ~/.config/photolab/models.json, {"subject": "<path>"}.
class AutoMasks : public QObject {
    Q_OBJECT

public:
    AutoMasks(EditSession &edit, PhotoLibrary &library, QObject *parent = nullptr);
    ~AutoMasks() override;

    static QString settingsPath();

    // The chosen model, its name and license for showing, and whether its file is still there.
    QString modelPath() const { return m_path; }
    QString modelName() const;
    QString modelLicense() const;
    bool modelReady() const;
    // Checking a file the user picked (it is read whole, off the UI thread), or running a selection.
    bool checking() const { return m_checking; }
    bool running() const { return m_running; }
    // What happened last, for the Masks tab: empty, or a sentence.
    QString message() const { return m_message; }

    // Checks the file and, when it is a known model, keeps it as the subject model.
    void chooseModel(const QString &path);
    // Finds the subject: a new mask (index -1), or a part of mask index added (0), subtracted (1), or
    // intersected (2). False when not started (no model, one running, no photo).
    bool selectSubject(int index, int mode);
    // Stops the running selection; nothing changes.
    void cancel();

    // Tests: the models recognized in place of automask::knownModels().
    void setModels(std::vector<automask::Model> models) { m_models = std::move(models); }

signals:
    void changed();
    // A selection ended: the mask it made or changed, or -1, and message().
    void finished(int mask, const QString &message);

private:
    void ran();
    // Why a selection for mask index (-1 a new one) has no room on the open photo, or empty.
    QString noRoom(int index) const;
    void load();
    bool save(const QString &path);

    EditSession &m_edit;
    PhotoLibrary &m_library;
    std::vector<automask::Model> m_models;
    QString m_path;
    QString m_message;
    bool m_checking = false;
    bool m_running = false;
    // What the running selection was for: the photo's key, the mask's id (empty for a new mask), mode.
    QString m_photo;
    QString m_mask;
    int m_mode = 0;
    std::shared_ptr<automask::Cancel> m_cancel;
    QFutureWatcher<automask::Result> m_watcher;
    QFutureWatcher<std::pair<automask::Status, automask::Model>> m_checker;
    QString m_checkedPath;
};
