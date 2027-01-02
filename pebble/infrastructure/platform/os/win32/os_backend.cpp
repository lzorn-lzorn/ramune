// os_backend_win32.cpp —— os::real_os 的 Windows 实现(UID 生成).
//
// 修复点: makeUId 原为非 static 成员却以 os::real_os::makeUId() 静态形式调用,
// MSVC 下无法编译; 现统一为 static, 失败时回退 uid::makeGUIdWithoutBackend().

#include <infrastructure/platform/os/os.hpp>

#include <cstring>

#include <foundation/common.hpp>
#include <infrastructure/platform/utilities/uid.hpp>

#include <windows.h>
#include <objbase.h>

#pragma comment(lib, "ole32.lib")

namespace pebble::infra::platform {

class [[maybe_unused]] os::real_os {
public:
    static uid makeUId() noexcept {
        GUID Guid{};
        if (SUCCEEDED(CoCreateGuid(&Guid))) {
            uid Result{};
            std::memcpy(&Result, &Guid, sizeof(Guid));
            return Result;
        }
        // CoCreateGuid 失败时不静默返回全零, 走回退保证总能拿到一个值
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
