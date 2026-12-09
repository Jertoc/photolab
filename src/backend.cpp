#include "backend.h"
#include "filepicker.h"

#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>

QVariantList Backend::photos() const {
    QVariantList list;
    for (const auto &photo : m_photos)
        list.append(QFileInfo(photo.path).fileName());
    return list;
}

QString Backend::name() const {
    return m_selected < 0 ? QString() : QFileInfo(m_photos[m_selected].path).fileName();
}

QSize Backend::dimensions() const {
    if (m_selected < 0)
        return {};
    const auto &photo = m_photos[m_selected];
    return photo.edits().crop.isEmpty() ? rotatedSize(photo.size, photo.edits().rotation) : photo.edits().crop.size();
}

QRectF Backend::cropRect() const {
    const QRectF full(0, 0, 1, 1);
    if (m_selected < 0 || m_photos[m_selected].edits().crop.isEmpty())
        return full;
    const auto &photo = m_photos[m_selected];
    const auto size = rotatedSize(photo.size, photo.edits().rotation);
    const auto rect = photo.edits().crop;
    return {double(rect.x()) / size.width(), double(rect.y()) / size.height(),
            double(rect.width()) / size.width(), double(rect.height()) / size.height()};
}

QVariantList Backend::values() const {
    QVariantList list;
    const Adjustments edits = m_selected < 0 ? Adjustments{} : m_photos[m_selected].edits();
    for (int value : edits.values)
        list.append(value);
    return list;
}

bool Backend::canUndo() const {
    return m_selected >= 0 && m_photos[m_selected].step > 0;
}

bool Backend::canRedo() const {
    return m_selected >= 0 && m_photos[m_selected].step + 1 < m_photos[m_selected].history.size();
}

bool Backend::dirty() const {
    return std::any_of(m_photos.cbegin(), m_photos.cend(), [](const Photo &photo) {
        return !(photo.edits() == photo.exported);
    });
}

QImage Backend::image(const QString &id) const {
    if (id.startsWith("thumb/")) {
        bool ok;
        const int index = id.mid(6).toInt(&ok);
        return ok && index >= 0 && index < m_photos.size() ? m_photos[index].thumbnail : QImage();
    }
    if (id.startsWith("original/") && m_selected >= 0)
        return m_photos[m_selected].original;
    return id.startsWith("crop/") ? m_fullPreview : m_preview;
}

QUrl Backend::suggestedExport() const {
    if (m_selected < 0)
        return {};
    const QFileInfo info(m_photos[m_selected].path);
    return QUrl::fromLocalFile(info.absolutePath() + '/' + info.completeBaseName() + "-edited.jpg");
}

void Backend::setBusy(bool busy) {
    m_busy = busy;
    emit busyChanged();
}

void Backend::importPhotos(const QList<QUrl> &urls) {
    if (m_busy)
        return;
    QStringList paths;
    for (const auto &url : urls) {
        const auto path = QFileInfo(url.toLocalFile()).canonicalFilePath();
        if (url.isLocalFile() && !path.isEmpty() && !paths.contains(path) &&
            std::none_of(m_photos.cbegin(), m_photos.cend(), [&](const Photo &p) { return p.path == path; }))
            paths.append(path);
    }
    if (paths.isEmpty()) {
        emit statusChanged(1);
        return;
    }
    setBusy(true);
    auto *watcher = new QFutureWatcher<QList<Photo>>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, paths] {
        const auto imported = watcher->result();
        watcher->deleteLater();
        const int index = m_photos.size();
        if (!imported.isEmpty()) {
            m_photos.append(imported);
            emit photosChanged();
            select(index);
        }
        emit statusChanged(imported.size() != paths.size() ? 2 : 0);
        setBusy(false);
    });
    watcher->setFuture(QtConcurrent::run([paths] {
        QList<Photo> result;
        for (const auto &path : paths) {
            const QImage image = readPhoto(path);
            if (image.isNull())
                continue;
            Photo photo;
            photo.path = path;
            photo.size = image.size();
            photo.original = image.scaled(QSize(1280, 1280).boundedTo(image.size()),
                                          Qt::KeepAspectRatio, Qt::SmoothTransformation);
            photo.thumbnail = photo.original.scaled(136, 88, Qt::KeepAspectRatioByExpanding,
                                                    Qt::SmoothTransformation);
            result.append(std::move(photo));
        }
        return result;
    }));
}

void Backend::exportPhoto(const QUrl &url) {
    if (m_busy || m_selected < 0 || !url.isLocalFile())
        return;
    const QString path = url.toLocalFile();
    if (std::any_of(m_photos.cbegin(), m_photos.cend(), [&](const Photo &p) {
            return sameFile(p.path, path);
        })) {
        emit statusChanged(3);
        return;
    }
    setBusy(true);
    const int index = m_selected;
    const QString source = m_photos[index].path;
    const Adjustments edits = m_photos[index].edits();
    auto *watcher = new QFutureWatcher<bool>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, index, edits] {
        const bool success = watcher->result();
        watcher->deleteLater();
        if (success)
            m_photos[index].exported = edits;
        emit statusChanged(success ? 4 : 5);
        setBusy(false);
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run([source, path, edits] {
        return writePhoto(developPhoto(readPhoto(source), edits), path);
    }));
}

void Backend::select(int index) {
    if (index >= 0 && index < m_photos.size() && index != m_selected) {
        m_selected = index;
        finishAdjustment();
        refresh();
    }
}

void Backend::refresh(bool rebuildBase) {
    const auto &photo = m_photos[m_selected];
    const auto &edits = photo.edits();
    if (rebuildBase)
        m_fullPreview = developBasePhoto(photo.original, edits);
    m_preview = applyEffects(cropPhoto(m_fullPreview, edits.crop, rotatedSize(photo.size, edits.rotation)), edits);
    std::array<int, 64> bins{};
    for (int y = 0; y < m_preview.height(); y += 3) {
        const auto *line = reinterpret_cast<const QRgb *>(m_preview.constScanLine(y));
        for (int x = 0; x < m_preview.width(); x += 3)
            ++bins[qGray(line[x]) / 4];
    }
    const int peak = *std::max_element(bins.begin(), bins.end());
    m_histogram.clear();
    for (int bin : bins)
        m_histogram.append(peak ? double(bin) / peak : 0.0);
    ++m_revision;
    emit changed();
}

void Backend::push(const Adjustments &edits, bool rebuildBase) {
    auto &photo = m_photos[m_selected];
    if (photo.edits() == edits)
        return;
    photo.history.resize(photo.step + 1);
    photo.history.append(edits);
    ++photo.step;
    refresh(rebuildBase);
}

int Backend::controlMinimum(int control) const {
    return Adjustments::minimum(static_cast<Adjustments::Control>(control));
}

int Backend::controlMaximum(int control) const {
    return Adjustments::maximum(static_cast<Adjustments::Control>(control));
}

void Backend::adjust(int control, int value) {
    if (m_selected < 0 || control < 0 || control >= Adjustments::Count)
        return;
    auto &photo = m_photos[m_selected];
    auto edits = photo.edits();
    const auto kind = static_cast<Adjustments::Control>(control);
    value = std::clamp(value, Adjustments::minimum(kind), Adjustments::maximum(kind));
    if (edits.values[control] == value)
        return;
    edits.values[control] = value;
    const bool rebuildBase = kind < Adjustments::Texture;
    if (m_activeControl == control) {
        photo.history[photo.step] = edits;
        refresh(rebuildBase);
    } else {
        m_activeControl = control;
        push(edits, rebuildBase);
    }
}

void Backend::finishAdjustment() {
    m_activeControl = -1;
}

void Backend::undo() {
    finishAdjustment();
    if (canUndo()) {
        --m_photos[m_selected].step;
        refresh();
    }
}

void Backend::redo() {
    finishAdjustment();
    if (canRedo()) {
        ++m_photos[m_selected].step;
        refresh();
    }
}

void Backend::reset() {
    finishAdjustment();
    if (m_selected >= 0)
        push({});
}

void Backend::rotate(bool clockwise) {
    finishAdjustment();
    if (m_selected < 0)
        return;
    const auto &photo = m_photos[m_selected];
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const QRect crop = edits.crop;
    if (!crop.isEmpty()) {
        edits.crop = clockwise
            ? QRect(size.height() - crop.y() - crop.height(), crop.x(), crop.height(), crop.width())
            : QRect(crop.y(), size.width() - crop.x() - crop.width(), crop.height(), crop.width());
    }
    edits.rotation = (edits.rotation + (clockwise ? 1 : 3)) % 4;
    push(edits);
}

void Backend::applyCrop(const QRectF &rect) {
    if (m_selected < 0 || !qIsFinite(rect.left()) || !qIsFinite(rect.top()) ||
        !qIsFinite(rect.right()) || !qIsFinite(rect.bottom()))
        return;
    const auto bounded = rect.intersected(QRectF(0, 0, 1, 1));
    if (bounded.isEmpty())
        return;

    finishAdjustment();
    const auto &photo = m_photos[m_selected];
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const int x = std::min(size.width() - 1, qRound(bounded.left() * size.width()));
    const int y = std::min(size.height() - 1, qRound(bounded.top() * size.height()));
    const int right = qRound(bounded.right() * size.width());
    const int bottom = qRound(bounded.bottom() * size.height());
    const QRect crop(x, y, std::max(1, right - x), std::max(1, bottom - y));
    edits.crop = crop.size() == size ? QRect() : crop;
    push(edits);
}

void Backend::setPicker(FilePicker *picker) {
    m_picker = picker;
    connect(picker, &FilePicker::openSelected, this, &Backend::importPhotos);
    connect(picker, &FilePicker::exportSelected, this, [this](const QUrl &url) {
        if (m_selected == m_exportSelection)
            exportPhoto(url);
        else
            emit statusChanged(6);
    });
    connect(picker, &FilePicker::failed, this, &Backend::pickerFailed);
}

void Backend::openPicker() {
    if (m_picker && !m_busy)
        m_picker->openPhotos();
}

void Backend::exportCurrent() {
    if (m_picker && !m_busy && m_selected >= 0) {
        m_exportSelection = m_selected;
        m_picker->exportPhoto(suggestedExport());
    }
}
