#include "metadata/metadata.h"

#include <exiv2/exiv2.hpp>

#include <mutex>

namespace {
std::mutex xmpMutex;

// Exiv2 calls this around every use of the XMP toolkit, which is not
// thread-safe by itself.
void lockXmp(void *data, bool lock) {
    auto *mutex = static_cast<std::mutex *>(data);
    if (lock)
        mutex->lock();
    else
        mutex->unlock();
}
}

void ensureExiv2Initialized() {
    static std::once_flag once;
    std::call_once(once, [] {
        Exiv2::LogMsg::setLevel(Exiv2::LogMsg::mute);
        Exiv2::XmpParser::initialize(lockXmp, &xmpMutex);
#ifdef EXV_ENABLE_BMFF
        Exiv2::enableBMFF(true);
#endif
    });
}

QString exiv2Version() {
    ensureExiv2Initialized();
    return QString::fromStdString(Exiv2::versionString());
}
