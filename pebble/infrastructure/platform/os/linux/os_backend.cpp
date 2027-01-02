// os_backend_linux.cpp —— os::real_os 的 Linux 实现(UID 生成).
//
// Linux 无原生 GUID 生成 API, 统一走 uid::makeGUIdWithoutBackend() 回退.
// (原 sdl_backend.cpp 定义的是游离的 sdl3_backend 类且缺 return 语句,
//  既未接入 pimpl 契约也无法编译通过, 由本后端取代其职责.)

#include <infrastructure/platform/os/os.hpp>

#include <memory>

#include <foundation/common.hpp>
#include <infrastructure/platform/utilities/uid.hpp>

namespace pebble::infra::platform {

class [[maybe_unused]] os::real_os {
public:
    static uid makeUId() noexcept {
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
