#pragma once

#include <QFileSystemWatcher>
#include <QImage>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>

#include "fingerprintcache.h"
#include "originalcheck.h"

class CatalogSession;
class FilePicker;
class PhotoLibrary;
class ThumbnailCache;

// The selected photo's original file. A worker reads it into the original preview after checking it
// against its saved fingerprint; a file that is gone or no longer matches leaves the photo missing,
// shown from its cached offline preview. A same-size file with different bytes is flagged changed
// and stays offline until the user accepts it. A missing original can be retried, or relinked to a
// file elsewhere that matches its fingerprint. The selected file is watched, so an edit to it on
// disk reloads the preview. Accepting and relinking are catalog transfers. Accepting a changed file
// changes the original's fingerprint, so the same transfer reads and saves its source metadata again.
//
// Read ahead (issue #244): once the selected photo's preview is read, the photos beside it in the
// library's order are read too, on a worker and one at a time. Those reads, and the selected photo's,
// are kept with the stamp of the file they came from, so opening one of them again decodes nothing
// while its file keeps that stamp; the fingerprint check still runs as before.
class OfflineOriginals : public QObject {
    Q_OBJECT
public:
    OfflineOriginals(PhotoLibrary &library, CatalogSession &catalog, ThumbnailCache &thumbnails);

    // The picker shared with the rest of the editor; it asks for replacement photos.
    void setPicker(FilePicker *picker) { m_picker = picker; }

    // The selected photo's preview in the built-in camera color, as Original, Before, and thumbnails
    // show it.
    QImage originalPreview() const { return m_originalPreview; }
    // The preview the edit develops from: the selected RAW's through its camera profile once read
    // (issue #144), else originalPreview().
    QImage developedPreview() const;
    // The open photo's preview for edits naming profile: originalPreview() for none (or a photo that
    // takes none), the read through it when that is the one read, else null, for the caller to read.
    QImage previewThrough(const QString &profile) const;
    // Forgets a missing or failed read, so the next loadProfilePreview tries again: for a profile
    // added back to the store, or chosen again.
    // With discardReadUnderWay, a read begun before now isn't kept either: for a profile added back,
    // which such a read may have found missing. Not for a choice, whose read is already the new one.
    void retryProfilePreview(bool discardReadUnderWay = false);
    // Forgets the read through the open photo's profile whatever it found, and any read under way,
    // so the next reads it afresh: for a profile removed from the store (slice 5c).
    void forgetProfilePreview();
    // The selected RAW's camera profile isn't in the store, or the photo couldn't be developed
    // through it; the edit shows in the built-in color meanwhile.
    bool cameraProfileMissing() const;
    bool cameraProfileFailed() const;
    // Reads the selected RAW's preview through its chosen profile, unless it is read or being read
    // for this preview and profile, or the photo has none; sourceUpdated follows when it's done.
    void loadProfilePreview();
    // Whether a preview worker is running.
    bool loading() const { return m_loadingPreview; }
    bool sourceReady() const;
    bool sourceMissing() const;
    // The saved path holds a readable photo of the same size whose bytes no longer match the fingerprint.
    bool sourceChanged() const;
    bool offlinePreviewReady() const { return sourceMissing() && !m_originalPreview.isNull(); }

    // Forgets the preview and any pending replacement choice, for a new catalog.
    void reset();
    // Selects row and shows original as its preview until the worker has checked the file.
    void select(int row, QImage original);
    // Watches the selected photo's file, and only it.
    void watchSelectedSource();
    // Starts a worker for the selected photo's preview unless one is running or nothing is needed.
    void loadSelectedPreview();

    void retrySource();
    // Accepts the changed file at the saved path as this photo's original, after the user confirms.
    void acceptChangedSource();
    void chooseReplacement();
    // The picker's answer to chooseReplacement; dropped if the selection changed since.
    void replacementSelected(const QUrl &url);
    void relinkOriginal(const QUrl &url);

signals:
    // The selected photo's preview or source state changed; the owner refreshes the edit.
    void sourceUpdated();
    // The selected photo now has a new path; the owner refilters and rebuilds the library views.
    void relinked();
    // The original at row was read and matched its fingerprint, before sourceUpdated.
    void originalLoaded(int row);

private:
    // A photo's preview read, and the stamp of the file it was read from: invalid when the file
    // changed during the read or too recently to trust its stamp (see stampSettled).
    struct ReadAhead {
        QString path;
        QSize size;
        bool oriented = false;
        FileStamp stamp;
        PreviewSource read;
    };
    static ReadAhead readSource(const QString &path, const QSize &size, bool oriented);
    // The kept read for photo, if any, whatever its stamp.
    const ReadAhead *keptRead(const QString &path, const QSize &size, bool oriented) const;
    // Keeps read, the most recent first, forgetting the oldest beyond a few.
    void keepRead(ReadAhead read);
    // Starts reading the next unread photo beside the selected one, unless a read is running.
    void readAhead();

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    ThumbnailCache &m_thumbnails;
    FilePicker *m_picker = nullptr;
    QImage m_originalPreview;
    bool m_loadingPreview = false;
    // The profiled preview, and the photo, original preview, and profile it was read for.
    struct ProfilePreview {
        QString photo;
        qint64 original = 0;
        QString profile;
        QImage image;
        bool missing = false;
        bool failed = false;
    };
    ProfilePreview m_profilePreview;
    // Counts forgotten reads, so one finishing after it was forgotten isn't kept.
    int m_profileGeneration = 0;
    bool m_loadingProfile = false;
    // The selected photo, its preview, and the profile it develops through, as ProfilePreview names
    // them; an empty profile for none.
    ProfilePreview wantedProfilePreview() const;
    bool profilePreviewCurrent() const;
    int m_sourceGeneration = 0;
    QString m_relinkSelection;
    QFileSystemWatcher m_sourceWatcher;
    QList<ReadAhead> m_kept;
    bool m_readingAhead = false;
};

namespace offline_originals_testing {
// Runs in each preview worker after it has read the original and compared it with the saved
// fingerprint, so a test can hold the worker there while the file changes. Empty removes it.
void setPreviewCheckedHook(std::function<void()> hook);
// Read-ahead results kept so far in this process, counted on the GUI thread (issue #244), so a test can
// wait for one rather than for a time.
quint64 readsAheadKept();
}
