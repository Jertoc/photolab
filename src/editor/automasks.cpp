#include "automasks.h"

#include "editsession.h"
#include "photolibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrent>

#include <algorithm>

namespace {
// The model of select, or of one part of a two-file model ("object-decoder"); a two-file model's
// select alone gives its first part.
const automask::Model *modelFor(const std::vector<automask::Model> &models, const QString &select) {
    const QString name = select.section('-', 0, 0), part = select.section('-', 1);
    for (const auto &model : models)
        if (model.select == name && (part.isEmpty() || model.part == part))
            return &model;
    return nullptr;
}

// The selections, in the order the Masks tab shows them.
const QStringList &selections() {
    static const QStringList all{QStringLiteral("subject"), QStringLiteral("sky"), QStringLiteral("people")};
    return all;
}
// Every one-file model kept in models.json: the selections, then lens blur's depth model (issue #25).
const QStringList &oneFileModels() {
    static const QStringList all = selections() + QStringList{QStringLiteral("depth")};
    return all;
}
// Whether a coverage map (Format_Grayscale8) selects anything: some pixel at least half covered.
bool selectsAnything(const QImage &coverage) {
    for (int y = 0; y < coverage.height(); ++y) {
        const uchar *line = coverage.constScanLine(y);
        if (std::any_of(line, line + coverage.width(), [](uchar value) { return value >= 128; }))
            return true;
    }
    return false;
}
}  // namespace

AutoMasks::AutoMasks(EditSession &edit, PhotoLibrary &library, QObject *parent)
    : QObject(parent), m_edit(edit), m_library(library), m_models(automask::knownModels()) {
    load();
    connect(&m_watcher, &QFutureWatcher<automask::Result>::finished, this, &AutoMasks::ran);
    connect(&m_checker, &QFutureWatcher<std::pair<automask::Status, automask::Model>>::finished, this, [this] {
        m_checking = false;
        const auto [status, model] = m_checker.result();
        if (status == automask::Status::Ok && (oneFileModels().contains(model.select) || !model.part.isEmpty())) {
            const bool saved = save(model.select, m_checkedPath, model.part);
            m_message = saved && !model.part.isEmpty() && !modelReady(model.select)
                            ? tr("%1 is kept. Choose the other file of the model too.").arg(model.name)
                        : saved
                            ? tr("%1 is ready. It runs on this computer only.").arg(model.name)
                            : m_settingsUnreadable
                                ? tr("The model is fine, but Photo Lab couldn't read its settings file %1, so it left it unchanged. Fix or remove that file, then choose the model again.").arg(QDir::toNativeSeparators(settingsPath()))
                                : tr("The model is fine, but Photo Lab couldn't save the setting.");
        } else if (status == automask::Status::NoModel) {
            m_message = tr("That file can't be read.");
        } else {
            // Each selection's model, by name and file.
            QStringList wanted;
            for (const QString &select : oneFileModels())
                if (const automask::Model *model = modelFor(m_models, select))
                    wanted << tr("%1 (%2)").arg(model->name, QFileInfo(model->source).fileName());
            // And each file of a two-file model (Select object's).
            for (const auto &model : m_models)
                if (!model.part.isEmpty())
                    wanted << tr("%1 (%2)").arg(model.name, QFileInfo(model.source).fileName());
            // "A", "A and B", "A, B and C".
            const QString last = wanted.isEmpty() ? QString() : wanted.takeLast();
            const QString all = wanted.isEmpty() ? last : tr("%1 and %2").arg(wanted.join(tr(", ")), last);
            m_message = tr("That file isn't a model Photo Lab knows. It knows %1.").arg(all);
        }
        emit changed();
    });
}

AutoMasks::~AutoMasks() {
    if (m_cancel)
        m_cancel->cancel();
    m_watcher.waitForFinished();
    m_checker.waitForFinished();
}

QString AutoMasks::settingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/models.json";
}

void AutoMasks::load() {
    // A settings file that is there but can't be read as a JSON object is left alone: save()
    // refuses to replace it, so nothing the user (or a later Photo Lab) wrote there is lost.
    m_settings = {};
    m_paths.clear();
    m_settingsUnreadable = false;
    QFile file(settingsPath());
    if (!file.exists())
        return;
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaxSettingsBytes) {
        m_settingsUnreadable = true;
        return;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        m_settingsUnreadable = true;
        return;
    }
    m_settings = document.object();
    for (const QString &select : oneFileModels())
        if (const auto path = m_settings.value(select); path.isString())
            m_paths.insert(select, path.toString());
    // Select object's two files.
    const QJsonObject object = m_settings.value("object").toObject();
    for (const char *part : {"encoder", "decoder"})
        if (const auto path = object.value(QLatin1String(part)); path.isString())
            m_paths.insert(QStringLiteral("object-") + QLatin1String(part), path.toString());
}

bool AutoMasks::save(const QString &select, const QString &path, const QString &part) {
    // Read again first: the file may have been fixed, or changed by another Photo Lab, since.
    load();
    if (m_settingsUnreadable)
        return false;
    // Keys this build doesn't know (a later Photo Lab's models) are written back as they were.
    QJsonObject object = m_settings;
    if (part.isEmpty()) {
        object.insert(select, path);
    } else {
        // The other part, and any key a later Photo Lab adds beside them, kept.
        QJsonObject parts = object.value(select).toObject();
        parts.insert(part, path);
        object.insert(select, parts);
    }
    QDir().mkpath(QFileInfo(settingsPath()).absolutePath());
    QSaveFile file(settingsPath());
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(object).toJson()) < 0 || !file.commit())
        return false;
    m_settings = object;
    m_paths.insert(part.isEmpty() ? select : select + '-' + part, path);
    return true;
}

QString AutoMasks::modelName(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->name : QString();
}

QString AutoMasks::modelTraining(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->training : QString();
}

QString AutoMasks::modelLicense(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->license : QString();
}

bool AutoMasks::modelReady(const QString &select) const {
    if (select == QLatin1String("object"))
        return modelReady(QStringLiteral("object-encoder")) && modelReady(QStringLiteral("object-decoder"));
    const QString path = m_paths.value(select);
    return !path.isEmpty() && QFileInfo(path).isFile();
}

bool AutoMasks::embeddingKept() const {
    return m_embedding.valid() && m_library.selected() >= 0 && m_library.selectedPhoto().key() == m_embeddedPhoto &&
           m_edit.autoMaskInput() == m_embeddedInput;
}

void AutoMasks::chooseModel(const QString &path, const QString &tab) {
    // Not while a model runs (review of #228): the check's message would replace the run's.
    if (m_checking || m_running || path.isEmpty())
        return;
    m_checking = true;
    m_messageTab = tab;
    m_checkedPath = path;
    m_message = tr("Checking the model…");
    emit changed();
    const auto models = m_models;
    m_checker.setFuture(QtConcurrent::run([path, models] {
        automask::Model model;
        const automask::Status status = automask::identify(path, models, &model);
        return std::make_pair(status, model);
    }));
}

bool AutoMasks::makeDepth() {
    const QString depth = QStringLiteral("depth");
    if (m_running || m_checking || m_library.selected() < 0 || !modelFor(m_models, depth))
        return false;
    m_messageTab = depth;
    if (!modelReady(depth)) {
        m_message = tr("Choose the model file first.");
        emit changed();
        return false;
    }
    // The photo as it is, unblurred and without masks, as the selections see it.
    const QImage input = m_edit.autoMaskInput();
    if (input.isNull())
        return false;
    m_select = depth;
    m_photo = m_library.selectedPhoto().key();
    m_mask.clear();
    m_encoded.reset();
    m_cancel = std::make_shared<automask::Cancel>();
    m_running = true;
    m_message = tr("Making the depth map…");
    emit changed();
    std::vector<automask::Model> models;
    for (const auto &model : m_models)
        if (model.select == depth)
            models.push_back(model);
    const QString path = m_paths.value(depth);
    const auto cancel = m_cancel;
    m_watcher.setFuture(QtConcurrent::run([path, models, input, cancel] {
        return automask::depth(path, models, input, *cancel);
    }));
    return true;
}

bool AutoMasks::select(const QString &select, int index, int mode, bool invert) {
    // An object needs its box: selectObject(); depth isn't a selection: makeDepth().
    if (select == QLatin1String("object") || select == QLatin1String("depth"))
        return false;
    return start(select, index, mode, invert, {});
}

bool AutoMasks::selectObject(const QRectF &box, int index, int mode) {
    if (!Adjustments::Mask::validBox(box))
        return false;
    return start(QStringLiteral("object"), index, mode, false, box);
}

bool AutoMasks::start(const QString &select, int index, int mode, bool invert, const QRectF &box) {
    if (m_running || m_checking || m_library.selected() < 0 || !modelFor(m_models, select))
        return false;
    m_messageTab = QStringLiteral("masks");
    if (!modelReady(select)) {
        m_message = tr("Choose the model file first.");
        emit changed();
        return false;
    }
    const auto &photo = m_library.selectedPhoto();
    const auto &masks = photo.edits().masks;
    if (index >= int(masks.size()) || mode < 0 || mode > 2)
        return false;
    // Checked before the model runs, not after (review of #220).
    if (const QString why = noRoom(index); !why.isEmpty()) {
        m_message = why;
        emit changed();
        return false;
    }
    const QImage input = m_edit.autoMaskInput();
    if (input.isNull())
        return false;
    m_select = select;
    m_photo = photo.key();
    m_mask = index < 0 ? QString() : masks[std::size_t(index)].id;
    m_mode = index < 0 ? 0 : mode;
    m_invert = invert;
    m_box = box;
    m_cancel = std::make_shared<automask::Cancel>();
    m_running = true;
    m_message = select == QLatin1String("sky")    ? tr("Finding the sky…")
                : select == QLatin1String("people") ? tr("Finding people…")
                : select == QLatin1String("object") ? tr("Finding the object…")
                : invert                            ? tr("Finding the background…")
                                                 : tr("Finding the subject…");
    emit changed();
    const auto cancel = m_cancel;
    // Only this selection's models: a file that became the other's model is no longer this one.
    std::vector<automask::Model> models;
    for (const auto &model : m_models)
        if (model.select == select)
            models.push_back(model);
    if (select == QLatin1String("object")) {
        // The photo's embedding, kept from the last object on it as it is now, or made first.
        const bool kept = m_embedding.valid() && m_embeddedPhoto == m_photo && m_embeddedInput == input;
        const auto embedding = std::make_shared<automask::Embedding>(kept ? m_embedding : automask::Embedding());
        m_encoded = kept ? nullptr : embedding;
        m_input = input;
        const QString encoder = m_paths.value("object-encoder"), decoder = m_paths.value("object-decoder");
        m_watcher.setFuture(QtConcurrent::run([encoder, decoder, models, input, box, cancel, embedding] {
            if (!embedding->valid()) {
                automask::Result result;
                result.status = automask::encode(encoder, models, input, *cancel, embedding.get(), &result.detail);
                if (result.status != automask::Status::Ok)
                    return result;
            }
            return automask::decode(decoder, models, *embedding, box, *cancel);
        }));
        return true;
    }
    m_encoded.reset();
    const QString path = m_paths.value(select);
    m_watcher.setFuture(QtConcurrent::run([path, models, input, cancel] {
        return automask::select(path, models, input, *cancel);
    }));
    return true;
}

QString AutoMasks::noRoom(int index) const {
    const Adjustments &edits = m_library.selectedPhoto().edits();
    if (edits.hasUnknownMasks())
        return tr("This photo has masks from a newer Photo Lab, so it can't take another.");
    if (edits.autoParts() >= Adjustments::Mask::MaxAutoParts)
        return tr("A photo holds at most %1 automatic selections.").arg(Adjustments::Mask::MaxAutoParts);
    if (index < 0 && edits.masks.size() >= std::size_t(Adjustments::MaxMasks))
        return tr("A photo holds at most %1 masks.").arg(Adjustments::MaxMasks);
    if (index >= 0 && edits.masks[std::size_t(index)].partCount() >= Adjustments::Mask::MaxParts)
        return tr("A mask holds at most %1 parts.").arg(Adjustments::Mask::MaxParts);
    return {};
}

void AutoMasks::cancel() {
    if (m_cancel)
        m_cancel->cancel();
}

void AutoMasks::ran() {
    m_running = false;
    const automask::Result result = m_watcher.result();
    const bool canceled = m_cancel && m_cancel->canceled();
    m_cancel.reset();
    int made = -1;
    using automask::Status;
    // An embedding made on the way is kept for the next box on this photo, whatever became of this one.
    if (m_encoded && m_encoded->valid()) {
        m_embedding = *m_encoded;
        m_embeddedPhoto = m_photo;
        m_embeddedInput = m_input;
    }
    m_encoded.reset();
    m_input = QImage();
    if (m_select == QLatin1String("depth")) {
        if (canceled || result.status == Status::Canceled)
            m_message = tr("Making the depth map was canceled. Nothing changed.");
        else if (result.status == Status::NoModel)
            m_message = tr("The model file is gone. Choose it again.");
        else if (result.status == Status::Unrecognized)
            m_message = tr("The model file changed and isn't one Photo Lab knows. Choose it again.");
        else if (result.status == Status::InvalidOutput)
            m_message = tr("The model found no depth in this photo. Nothing changed.");
        else if (result.status != Status::Ok)
            m_message = result.detail.isEmpty() ? tr("The model couldn't run. Nothing changed.")
                                                : tr("The model couldn't run (%1). Nothing changed.").arg(result.detail);
        else if (m_library.selected() < 0 || m_library.selectedPhoto().key() != m_photo)
            m_message = tr("Another photo was opened, so the depth map was dropped.");
        else if (m_edit.setLensBlurMap(result.coverage, result.model.id, result.model.sha256))
            m_message.clear();
        else
            m_message = tr("Photo Lab couldn't add the depth map to this photo. Nothing changed.");
        emit changed();
        emit depthFinished(m_message.isEmpty(), m_message);
        return;
    }
    if (canceled || result.status == Status::Canceled) {
        m_message = m_select == QLatin1String("sky")    ? tr("Select sky canceled. Nothing changed.")
                    : m_select == QLatin1String("people") ? tr("Select people canceled. Nothing changed.")
                    : m_select == QLatin1String("object") ? tr("Select object canceled. Nothing changed.")
                    : m_invert                            ? tr("Select background canceled. Nothing changed.")
                                                     : tr("Select subject canceled. Nothing changed.");
    } else if (result.status == Status::NoModel) {
        m_message = tr("The model file is gone. Choose it again.");
    } else if (result.status == Status::Unrecognized) {
        m_message = tr("The model file changed and isn't one Photo Lab knows. Choose it again.");
    } else if (result.status == Status::InvalidOutput) {
        m_message = tr("The model gave an unusable result. Nothing changed.");
    } else if (result.status != Status::Ok) {
        m_message = result.detail.isEmpty() ? tr("The model couldn't run. Nothing changed.")
                                            : tr("The model couldn't run (%1). Nothing changed.").arg(result.detail);
    } else if (m_library.selected() < 0 || m_library.selectedPhoto().key() != m_photo) {
        m_message = tr("Another photo was opened, so the selection was dropped.");
    } else if (!selectsAnything(result.coverage)) {
        // An empty mask would only look like a selection (review of #224); the background of no
        // subject is no selection either.
        m_message = m_select == QLatin1String("sky")      ? tr("The model found no sky in this photo. Nothing changed.")
                    : m_select == QLatin1String("people") ? tr("The model found no people in this photo. Nothing changed.")
                    : m_select == QLatin1String("object") ? tr("The model found no object in the box. Nothing changed.")
                                                          : tr("The model found no subject in this photo. Nothing changed.");
    } else {
        // The mask it was asked for, wherever it is now.
        int index = -1;
        const auto &masks = m_library.selectedPhoto().edits().masks;
        for (std::size_t i = 0; i < masks.size(); ++i)
            if (masks[i].id == m_mask)
                index = int(i);
        if (!m_mask.isEmpty() && index < 0) {
            m_message = tr("The mask was removed, so the selection was dropped.");
        } else {
            // Room taken while it ran, or the photo not editable now.
            const QString why = noRoom(index);
            made = why.isEmpty()
                       ? m_edit.addAutoMask(index, m_mode, result.coverage, result.model.select, m_invert,
                                            result.model.id,
                                            // An object's: its encoder's hash, the decoder pinned beside it.
                                            m_select == QLatin1String("object") ? m_embedding.encoderSha256
                                                                                : result.model.sha256,
                                            m_box)
                       : -1;
            m_message = made >= 0         ? QString()
                        : !why.isEmpty() ? why
                                         : tr("Photo Lab couldn't add the selection to this photo. Nothing changed.");
        }
    }
    emit changed();
    emit finished(made, m_message);
}
