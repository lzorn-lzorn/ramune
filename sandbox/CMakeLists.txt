cmake_minimum_required(VERSION 3.30)

add_executable(pebble_sandbox main.cpp)

target_compile_features(pebble_sandbox PRIVATE cxx_std_23)
target_link_libraries(pebble_sandbox PRIVATE pebble)
