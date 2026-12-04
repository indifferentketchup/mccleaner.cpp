cmake_minimum_required(VERSION 3.24)
project(mccleaner_core LANGUAGES C CXX)

option(MCCLEANER_CORE_BUILD_TESTS "Build native C++20 unit tests" ON)

set(LIBDEFLATE_SOURCES
    third_party/libdeflate/lib/deflate_decompress.c
    third_party/libdeflate/lib/zlib_decompress.c
    third_party/libdeflate/lib/gzip_decompress.c
    third_party/libdeflate/lib/adler32.c
    third_party/libdeflate/lib/crc32.c
    third_party/libdeflate/lib/utils.c)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86)$" AND NOT EMSCRIPTEN)
    list(APPEND LIBDEFLATE_SOURCES third_party/libdeflate/lib/x86/cpu_features.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|aarch64|ARM64)" AND NOT EMSCRIPTEN)
    list(APPEND LIBDEFLATE_SOURCES third_party/libdeflate/lib/arm/cpu_features.c)
endif()

add_library(mccleaner_c_deps STATIC
    ${LIBDEFLATE_SOURCES}
    third_party/lz4/lz4.c)
set_target_properties(mccleaner_c_deps PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_compile_definitions(mccleaner_c_deps PRIVATE LIBDEFLATE_STATIC)
target_include_directories(mccleaner_c_deps PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdeflate
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lz4
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xxhash)

add_library(mccleaner_core STATIC
    src/compress.cpp
    src/mapcolor_table.cpp
    src/nbt.cpp
    src/planner.cpp
    src/region.cpp)
target_compile_features(mccleaner_core PUBLIC cxx_std_20)
target_include_directories(mccleaner_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mccleaner_core PRIVATE mccleaner_c_deps)
if(NOT MSVC)
    target_compile_options(mccleaner_core PRIVATE -Wall -Wextra)
endif()

if(MCCLEANER_CORE_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_executable(mccleaner_tests tests/test_core.cpp)
    target_compile_features(mccleaner_tests PRIVATE cxx_std_20)
    target_link_libraries(mccleaner_tests PRIVATE mccleaner_core mccleaner_c_deps)
    if(NOT MSVC)
        target_compile_options(mccleaner_tests PRIVATE -Wall -Wextra)
    endif()
endif()
