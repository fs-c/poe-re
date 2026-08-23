cmake_minimum_required(VERSION 3.20)
project(poe-memdump LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(poe-memdump
    src/main.cpp
    src/process.cpp
    src/pattern.cpp
    src/handle.cpp
    src/life.cpp
    src/player.cpp
    src/inventory.cpp
)

target_include_directories(poe-memdump PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(poe-memdump PRIVATE cxx_std_20)

if (MSVC)
    target_compile_options(poe-memdump PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(poe-memdump PRIVATE -Wall -Wextra -Wpedantic)
endif()
