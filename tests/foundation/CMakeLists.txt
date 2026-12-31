add_catch2_test(test_flat_hash_table flat_hash_table.cpp)
add_catch2_test(test_dynamic_array dynamic_array.cpp)
add_catch2_test(test_inlined_array inlined_array.cpp)
add_catch2_test(test_shared_ref shared_ref.cpp)
add_catch2_test(test_stable_sequence stable_sequence.cpp)
add_catch2_test(test_intrusive_ptr intrusive_ptr.cpp)
add_catch2_test(test_intrusive_rbtree intrusive_rbtree.cpp)
add_catch2_test(test_ploy ploy.cpp)
add_catch2_test(test_concurrent_buffer concurrent_buffer.cpp)

# 内存子系统冒烟/压力测试: 同一源码注册两个目标, 覆盖编译开关两端 ——
# 全特性(监控+守卫+空闲链保护+UAF 隔离)与零开销基线(全关)。
# 注意: 模块为 header-only, 编译开关经 target_compile_definitions 直接
# 作用于测试 TU(头内 Build.hpp 默认全关, 定义显式覆盖)。
add_executable(test_memory_smoke memory_smoke.cpp)
target_link_libraries(test_memory_smoke PRIVATE pebble Catch2::Catch2WithMain)
target_compile_features(test_memory_smoke PRIVATE cxx_std_23)
target_compile_definitions(test_memory_smoke PRIVATE
    NEWMEM_ENABLE_MONITORING=1
    NEWMEM_ENABLE_GUARDS=1
    NEWMEM_ENABLE_FREELIST_PROTECTION=1
    NEWMEM_ENABLE_UAF_QUARANTINE=1)
catch_discover_tests(test_memory_smoke TEST_PREFIX "[full] ")

add_executable(test_memory_smoke_baseline memory_smoke.cpp)
target_link_libraries(test_memory_smoke_baseline PRIVATE pebble Catch2::Catch2WithMain)
target_compile_features(test_memory_smoke_baseline PRIVATE cxx_std_23)
catch_discover_tests(test_memory_smoke_baseline TEST_PREFIX "[baseline] ")