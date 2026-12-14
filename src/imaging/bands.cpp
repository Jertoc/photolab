#include "bands.h"

#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

void inBands(int height, const std::function<void(int, int)> &rows) {
    constexpr int band = 32;
    const int bands = (height + band - 1) / band;
    QThreadPool *pool = QThreadPool::globalInstance();
    const int busy = pool->contains(QThread::currentThread()) ? std::max(1, pool->activeThreadCount()) : 1;
    const int threads = std::clamp(QThread::idealThreadCount() / busy, 1, std::max(1, bands));
    std::atomic<int> next{0};
    const auto work = [&] {
        for (int b = next++; b < bands; b = next++)
            rows(b * band, std::min(height, (b + 1) * band));
    };
    std::vector<std::thread> workers;
    try {
        for (int t = 1; t < threads; ++t)
            workers.emplace_back(work);
    } catch (...) {
    }
    work();
    for (auto &worker : workers)
        worker.join();
}
