cmake_minimum_required(VERSION 3.20)
project(poe-re LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")

include(FetchContent)

add_library(libpoe STATIC
    src/poe/game.cpp
    src/poe/pattern.cpp
    src/poe/handle.cpp
    src/poe/life.cpp
    src/poe/player.cpp
    src/poe/inventory.cpp
    src/poe/flask.cpp
    src/poe/flask_auto.cpp
    src/poe/skill_auto.cpp
    src/poe/activity.cpp
    src/poe/buffs.cpp
    src/poe/skills.cpp
)
target_include_directories(libpoe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(libpoe PUBLIC cxx_std_20)
if (MSVC)
    target_compile_options(libpoe PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(libpoe PRIVATE -Wall -Wextra -Wpedantic)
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

add_library(poe-inproc SHARED
    src/overlay/dllmain.cpp
    src/overlay/actions.cpp
    src/overlay/overlay.cpp
    src/overlay/hud.cpp
    src/overlay/settings.cpp
)
set_target_properties(poe-inproc PROPERTIES
    PREFIX ""
    OUTPUT_NAME "poe-inproc"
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

add_executable(poe-load src/load.cpp)
target_include_directories(poe-load PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(poe-load PRIVATE cxx_std_20)
if (MSVC)
    target_compile_options(poe-load PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(poe-load PRIVATE UNICODE _UNICODE)
else()
    target_compile_options(poe-load PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Visual Studio does not write compile_commands.json. Emit one for clangd.
function(poe_cc_path out path)
    cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE abs)
    cmake_path(CONVERT "${abs}" TO_CMAKE_PATH_LIST abs)
    set(${out} "${abs}" PARENT_SCOPE)
endfunction()

function(poe_cc_entry out file)
    cmake_parse_arguments(PARSE_ARGV 2 ARG "" "" "INCLUDES")
    poe_cc_path(abs "${file}")
    poe_cc_path(dir "${CMAKE_BINARY_DIR}")
    set(args "\"clang\",\"--target=x86_64-pc-windows-msvc\",\"-std=c++20\",\"-fms-extensions\",\"-fms-compatibility\",\"-DUNICODE\",\"-D_UNICODE\",\"-DWIN32_LEAN_AND_MEAN\",\"-DNOMINMAX\"")
    foreach(inc IN LISTS ARG_INCLUDES)
        poe_cc_path(inc_abs "${inc}")
        string(APPEND args ",\"-I${inc_abs}\"")
    endforeach()
    string(APPEND args ",\"-c\",\"${abs}\"")
    set(${out} "  {\"directory\": \"${dir}\", \"file\": \"${abs}\", \"arguments\": [${args}]}" PARENT_SCOPE)
endfunction()

set(poe_cc_entries "")
set(poe_lib_inc "${CMAKE_SOURCE_DIR}/include")
foreach(src IN ITEMS
        src/poe/game.cpp src/poe/pattern.cpp src/poe/handle.cpp src/poe/life.cpp
        src/poe/player.cpp src/poe/inventory.cpp src/poe/flask.cpp
        src/poe/flask_auto.cpp src/poe/skill_auto.cpp src/poe/activity.cpp
        src/poe/buffs.cpp src/poe/skills.cpp)
    poe_cc_entry(entry "${src}" INCLUDES "${poe_lib_inc}")
    string(APPEND poe_cc_entries "${entry},\n")
endforeach()
foreach(src IN ITEMS
        src/overlay/dllmain.cpp src/overlay/actions.cpp
        src/overlay/overlay.cpp src/overlay/hud.cpp
        src/overlay/settings.cpp)
    poe_cc_entry(entry "${src}" INCLUDES
        "${poe_lib_inc}"
        "${imgui_SOURCE_DIR}"
        "${imgui_SOURCE_DIR}/backends"
        "${minhook_SOURCE_DIR}/include")
    string(APPEND poe_cc_entries "${entry},\n")
endforeach()
poe_cc_entry(entry src/load.cpp INCLUDES "${poe_lib_inc}")
string(APPEND poe_cc_entries "${entry}\n")
file(WRITE "${CMAKE_BINARY_DIR}/compile_commands.json" "[\n${poe_cc_entries}]\n")
