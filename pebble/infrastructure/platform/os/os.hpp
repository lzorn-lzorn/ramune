#pragma once

#include <memory>

#include <foundation/common.hpp>
#include <infrastructure/platform/utilities/uid.hpp>
namespace pebble::infra::platform{

class os {
public:
    os() noexcept;
    ~os();
    os(os&&) noexcept;
    os& operator=(os&&) noexcept;
    os(const os&) = delete;
    os& operator=(const os&) = delete;
    
    [[nodiscard]] uid makeUId() noexcept;
private:
    class real_os;
    std::unique_ptr<real_os> RealOSBackend;
};

}