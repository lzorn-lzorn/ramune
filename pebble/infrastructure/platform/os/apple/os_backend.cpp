// os_backend_apple.cpp —— os::real_os 的 macOS 实现(UID 生成, CoreFoundation).

#include <infrastructure/platform/os/os.hpp>

#include <cstring>
#include <memory>

#include <CoreFoundation/CoreFoundation.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/utilities/uid.hpp>

namespace pebble::infra::platform {

class [[maybe_unused]] os::real_os {
public:
    static uid makeUId() noexcept {
        if (CFUUIDRef const Uuid = CFUUIDCreate(kCFAllocatorDefault)) {
            CFUUIDBytes const Bytes = CFUUIDGetUUIDBytes(Uuid);
            CFRelease(Uuid);

            uid Result{};
            std::memcpy(&Result, &Bytes, sizeof(Bytes));
            return Result;
        }
        return uid::makeGUIdWithoutBackend();
    }
};

os::os() noexcept
    : RealOSBackend(std::make_unique<os::real_os>()) {
}

os::~os() = default;
os::os(os&&) noexcept = default;
os& os::operator=(os&&) noexcept = default;

uid os::makeUId() noexcept {
    return os::real_os::makeUId();
}

} // namespace pebble::infra::platform
