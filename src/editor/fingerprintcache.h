#pragma once

#include <QByteArray>
#include <QString>
#include <functional>

class QFileInfo;

// The parts of a file's status that the approved rule compares before trusting an earlier hash:
// size, modification time in nanoseconds, device, and inode.
struct FileStamp {
    qint64 size = -1;
    qint64 mtimeNs = 0;
    quint64 device = 0;
    quint64 inode = 0;

    bool isValid() const { return size >= 0; }
    bool operator==(const FileStamp &other) const {
        return size == other.size && mtimeNs == other.mtimeNs && device == other.device &&
               inode == other.inode;
    }
    bool operator!=(const FileStamp &other) const { return !(*this == other); }
};

FileStamp fileStamp(int descriptor);
FileStamp fileStamp(const QString &path);

// A SHA-256 digest and the status of the open file whose bytes produced it.
struct Fingerprint {
    QByteArray digest;
    FileStamp stamp;
};

// Hashes the file at info's path. Returns nothing if it can't be read, is cancelled, or changes while
// being hashed or since info was taken.
Fingerprint fingerprintFile(const QFileInfo &info, const std::function<bool()> &cancelled);

// Whether a stamp's modification time is far enough in the past to be trusted: a write in the same
// coarse filesystem tick could otherwise keep it unchanged. Also for what was decoded from a file.
bool stampSettled(const FileStamp &stamp);

// Whether the original at source still has the expected digest. A file whose stamp equals the one
// recorded when it last matched (in this process or persisted as `recorded`) is trusted without
// reading it; anything else gets a full hash, and only a match is recorded. An empty expected digest
// means there is nothing to compare, so the file matches.
bool originalMatches(const QString &catalog, const QString &id, const QByteArray &expected,
                     const FileStamp &recorded, const QFileInfo &source);

// Records that the photo's original had fingerprint.digest when its status was fingerprint.stamp.
void recordVerifiedOriginal(const QString &catalog, const QString &id, const Fingerprint &fingerprint);

namespace fingerprint_testing {
// Full hashes taken by fingerprintFile in this process.
quint64 hashCount();
// Forgets verifications held in memory, as a new process would.
void forgetVerified();
// Sets how long after its modification a file's stamp may be trusted, in seconds. Zero trusts
// every stamp, so tests that write files and check them at once can exercise the cache.
void setSettleSeconds(int seconds);
}
