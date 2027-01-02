# infrastructure 平台层测试.
#
# 三个测试可执行文件共用 child_main.hpp 的"子进程场景"实现:
# 以 --pebble-child 为首参启动时进入子进程模式, 供进程/IPC 测试 spawn 自身.

add_executable(test_process process.cpp)
target_link_libraries(test_process PRIVATE pebble Catch2::Catch2)
target_compile_features(test_process PRIVATE cxx_std_23)
catch_discover_tests(test_process)

add_executable(test_ipc ipc.cpp)
target_link_libraries(test_ipc PRIVATE pebble Catch2::Catch2)
target_compile_features(test_ipc PRIVATE cxx_std_23)
catch_discover_tests(test_ipc)

add_executable(test_process_tree process_tree.cpp)
target_link_libraries(test_process_tree PRIVATE pebble Catch2::Catch2)
target_compile_features(test_process_tree PRIVATE cxx_std_23)
catch_discover_tests(test_process_tree)

add_executable(test_watchdog watchdog.cpp)
target_link_libraries(test_watchdog PRIVATE pebble Catch2::Catch2)
target_compile_features(test_watchdog PRIVATE cxx_std_23)
catch_discover_tests(test_watchdog)
