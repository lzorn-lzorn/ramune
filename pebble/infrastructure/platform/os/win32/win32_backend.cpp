
#include <infrastructure/platform/os/os.hpp>
#include <infrastructure/platform/utilities/uid.hpp>
#include <foundation/common.hpp>

#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")

namespace pebble::infra::platform{

class [[maybe_unused]] os::real_os {
public:
    uid makeUId() noexcept {
        GUID Guid{};
        if (SUCCEEDED(CoCreateGuid(&Guid))) {
            uid Result{};
            std::memcpy(&Result, &Guid, sizeof(Guid));
            return Result;
        }
        // CoCreateGuid 失败时不应静默返回全零，走回退保证总能拿到一个值
        return uid::makeGUIdWithoutBackend();
    }
};

os::os() noexcept
    : RealOSBackend(std::make_unique<os::real_os>())
{

}

os::~os() = default;
os::os(os&&) noexcept = default;
os& os::operator=(os&&) noexcept = default;

uid os::makeUId() noexcept {
    return os::real_os::makeUId();
}

}