cmake_minimum_required(VERSION 3.20)
project(poe-memdump LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

add_library(libpoe STATIC
    src/process.cpp
    src/pattern.cpp
    src/handle.cpp
    src/life.cpp
    src/player.cpp
    src/inventory.cpp
    src/flask.cpp
    src/buffs.cpp
)
target_include_directories(libpoe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(libpoe PUBLIC cxx_std_20)

if (MSVC)
    target_compile_options(libpoe PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(libpoe PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(poe-memdump src/main.cpp)
target_link_libraries(poe-memdump PRIVATE libpoe)
if (MSVC)
    target_compile_options(poe-memdump PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(poe-memdump PRIVATE -Wall -Wextra -Wpedantic)
endif()

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.8
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
)
target_include_directories(imgui PUBLIC
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
)
target_compile_features(imgui PUBLIC cxx_std_20)
target_compile_definitions(imgui PRIVATE UNICODE _UNICODE)
if (NOT MSVC)
    target_compile_options(imgui PRIVATE -w)
endif()

add_executable(poe-gui WIN32
    src/gui/main.cpp
    src/gui/inspector.cpp
)
target_link_libraries(poe-gui PRIVATE libpoe imgui d3d11 dxgi d3dcompiler dwmapi)
target_compile_features(poe-gui PRIVATE cxx_std_20)
if (MSVC)
    target_compile_options(poe-gui PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(poe-gui PRIVATE UNICODE _UNICODE)
else()
    target_compile_options(poe-gui PRIVATE -Wall -Wextra -Wpedantic)
endif()
