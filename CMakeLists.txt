cmake_minimum_required(VERSION 3.20)
project(poe-memdump LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Keep LoadLibraryW(poe-inproc.dll) next to poe-load.exe for both Ninja and VS.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")

include(FetchContent)

add_library(libpoe STATIC
    src/process.cpp
    src/pattern.cpp
    src/handle.cpp
    src/life.cpp
    src/player.cpp
    src/inventory.cpp
    src/flask.cpp
    src/flask_auto.cpp
    src/activity.cpp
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

FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(minhook)

add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp"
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
    src/gui/host.cpp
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

add_library(poe-inproc SHARED
    src/inproc/dllmain.cpp
    src/inproc/actions.cpp
    src/inproc/overlay.cpp
    src/gui/inspector.cpp
)
set_target_properties(poe-inproc PROPERTIES
    PREFIX ""
    OUTPUT_NAME "poe-inproc"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/staged"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/staged"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/staged"
)
target_link_libraries(poe-inproc PRIVATE libpoe imgui minhook d3d11 d3d12 dxgi d3dcompiler dwmapi)
target_include_directories(poe-inproc PRIVATE "${minhook_SOURCE_DIR}/include")
target_compile_features(poe-inproc PRIVATE cxx_std_20)
target_compile_definitions(poe-inproc PRIVATE UNICODE _UNICODE)
if (MSVC)
    target_compile_options(poe-inproc PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(poe-inproc PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(poe-load src/inproc/load.cpp)
target_include_directories(poe-load PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(poe-load PRIVATE cxx_std_20)
if (MSVC)
    target_compile_options(poe-load PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(poe-load PRIVATE UNICODE _UNICODE)
else()
    target_compile_options(poe-load PRIVATE -Wall -Wextra -Wpedantic)
endif()
