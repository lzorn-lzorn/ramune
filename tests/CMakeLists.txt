enable_testing()

add_subdirectory(${CMAKE_SOURCE_DIR}/external/Catch2 ${CMAKE_BINARY_DIR}/catch2_build)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/external/Catch2/extras")
include(Catch)

add_subdirectory(foundation)
add_subdirectory(infrastructure)

