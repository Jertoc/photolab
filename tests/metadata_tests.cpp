// The Exiv2 metadata library.
#include <QRegularExpression>
#include <QtConcurrent>
#include <QtTest>
#include <numeric>
#include <vector>
#include "metadata/metadata.h"

class MetadataTests : public QObject {
    Q_OBJECT

private slots:
    void reportsExiv2Version() {
        const QString version = exiv2Version();
        const auto match = QRegularExpression("^(\\d+)\\.(\\d+)\\.\\d+").match(version);
        QVERIFY2(match.hasMatch(), qPrintable(version));
        const int major = match.captured(1).toInt(), minor = match.captured(2).toInt();
        QVERIFY2(major > 0 || minor >= 28, qPrintable(version));
    }

    void initializesOnceFromManyThreads() {
        // Initialization is idempotent and safe to race from worker threads.
        std::vector<int> jobs(32);
        std::iota(jobs.begin(), jobs.end(), 0);
        const QList<QString> versions = QtConcurrent::blockingMapped<QList<QString>>(jobs, [](int) {
            ensureExiv2Initialized();
            ensureExiv2Initialized();
            return exiv2Version();
        });
        QCOMPARE(versions.size(), 32);
        for (const auto &version : versions)
            QCOMPARE(version, exiv2Version());
    }
};

QTEST_GUILESS_MAIN(MetadataTests)
#include "metadata_tests.moc"
