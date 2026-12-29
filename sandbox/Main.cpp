//
// Created by Lzorn on 2026/12/29.
//

#include <print>
#include <pebble/foundation/common.hpp>

int main() {
    static_assert(pebble::isPowerOfTwo(pebble::Kibibyte), "Kibibyte must be a power of two");
    std::println("helloworld");
    return 0;
}
