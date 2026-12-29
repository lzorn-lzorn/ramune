//
// Created by Lzorn on 2026/12/29.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/common.hpp>

// smoke: 验证测试管线(Catch2 + catch_discover_tests + ctest)可用,
// flat_hash_table 组件落地后可替换为本文件真正的用例
TEST_CASE("common.hpp: isPowerOfTwo", "[foundation][common]") {
    REQUIRE(pebble::isPowerOfTwo(1));
    REQUIRE(pebble::isPowerOfTwo(1024));
    REQUIRE_FALSE(pebble::isPowerOfTwo(0));
    REQUIRE_FALSE(pebble::isPowerOfTwo(1023));
}

TEST_CASE("common.hpp: alignUp/alignDown", "[foundation][common]") {
    REQUIRE(pebble::alignUp(45, 64) == 64);
    REQUIRE(pebble::alignUp(64, 64) == 64);
    REQUIRE(pebble::alignUp(65, 64) == 128);
    REQUIRE(pebble::alignDown(127, 64) == 64);
}
