#pragma once

#include "imaging/automask.h"

#include <QFutureWatcher>
#include <QHash>
#include <QJsonObject>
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
// nothing. Each selection ("subject", "sky", "people") has its own model; their paths are kept in
// ~/.config/photolab/models.json, {"subject": "<path>", "sky": "<path>", "people": "<path>"}. Select
// object (slice 4) runs two files, MobileSAM's encoder and decoder, kept as "object": {"encoder":
// "<path>", "decoder": "<path>"} and chosen one at a time; the encoder's embedding of the open photo
// is kept, so another box on the same photo, as it is, runs only the decoder.
class AutoMasks : public QObject {
    Q_OBJECT

public:
    AutoMasks(EditSession &edit, PhotoLibrary &library, QObject *parent = nullptr);
    ~AutoMasks() override;

    static QString settingsPath();

    // The model chosen for a selection, its name and license for showing, and whether its file is
    // still there.
    // (Select object's two: "object-encoder" and "object-decoder"; "object" is ready with both.)
    QString modelPath(const QString &select) const { return m_paths.value(select); }
    QString modelName(const QString &select) const;
    QString modelLicense(const QString &select) const;
    QString modelTraining(const QString &select) const;
    bool modelReady(const QString &select) const;
    // Checking a file the user picked (it is read whole, off the UI thread), or running a selection.
    bool checking() const { return m_checking; }
    bool running() const { return m_running; }
    // What happened last: empty, or a sentence; and the tab it is for, "masks" or "depth" (lens
    // blur's, on the Effects tab).
    QString message() const { return m_message; }
    QString messageTab() const { return m_messageTab; }
    // Whether the running job makes a depth map, not a selection.
    bool makingDepth() const { return m_running && m_select == QLatin1String("depth"); }

    // Checks the file and, when it is a known model, keeps it as the model for what it selects (or
    // for depth); its messages are for tab.
    void chooseModel(const QString &path, const QString &tab = QStringLiteral("masks"));
    // Makes the open photo's depth map for lens blur (issue #25), keeping it as an undo step. False
    // when not started (no model, one running, no photo).
    bool makeDepth();
    // Finds the subject, the sky or people (select): a new mask (index -1), or a part of mask index added
    // (0), subtracted (1), or intersected (2), inverted when invert (the background is the subject
    // inverted). False when not started (no such selection, no model, one running, no photo).
    bool select(const QString &select, int index, int mode, bool invert = false);
    // Finds the object in box (fractions of the unturned photo, Mask::validBox) as select() does.
    bool selectObject(const QRectF &box, int index, int mode);
    // Whether the next object on the open photo, as it is, runs only the decoder (tests).
    bool embeddingKept() const;
    // Stops the running selection; nothing changes.
    void cancel();

    // Tests: the models recognized in place of automask::knownModels().
    void setModels(std::vector<automask::Model> models) { m_models = std::move(models); }

signals:
    void changed();
    // A selection ended: the mask it made or changed, or -1, and message().
    void finished(int mask, const QString &message);
    // A depth map ended: whether the photo has it, and message().
    void depthFinished(bool made, const QString &message);

private:
    void ran();
    // Why a selection for mask index (-1 a new one) has no room on the open photo, or empty.
    QString noRoom(int index) const;
    void load();
    // Keeps path as the model of select, or of a two-file model's part.
    bool save(const QString &select, const QString &path, const QString &part = {});
    bool start(const QString &select, int index, int mode, bool invert, const QRectF &box);

    EditSession &m_edit;
    PhotoLibrary &m_library;
    std::vector<automask::Model> m_models;
    QHash<QString, QString> m_paths;
    // models.json as read and last written, other keys included.
    QJsonObject m_settings;
    // Set when models.json is there but isn't a readable JSON object of at most MaxSettingsBytes.
    bool m_settingsUnreadable = false;
    static constexpr qint64 MaxSettingsBytes = 1024 * 1024;
    QString m_message;
    QString m_messageTab = QStringLiteral("masks");
    bool m_checking = false;
    bool m_running = false;
    // What the running selection was for: what it selects, the photo's key, the mask's id (empty for
    // a new mask), mode, and invert.
    QString m_select;
    QString m_photo;
    QString m_mask;
    int m_mode = 0;
    bool m_invert = false;
    QRectF m_box;
    // The encoder's last embedding: of the photo with key m_embeddedPhoto, as m_embeddedInput.
    automask::Embedding m_embedding;
    QString m_embeddedPhoto;
    QImage m_embeddedInput;
    // What the running object selection encoded, when it ran the encoder.
    std::shared_ptr<automask::Embedding> m_encoded;
    QImage m_input;
    std::shared_ptr<automask::Cancel> m_cancel;
    QFutureWatcher<automask::Result> m_watcher;
    QFutureWatcher<std::pair<automask::Status, automask::Model>> m_checker;
    QString m_checkedPath;
};
