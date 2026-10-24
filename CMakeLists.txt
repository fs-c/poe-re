cmake_minimum_required(VERSION 3.20)
project(poe-re LANGUAGES C CXX)

# The game-side code relies on MSVC structured exception handling (__try).
if (NOT MSVC)
    message(FATAL_ERROR "poe-re builds with MSVC or clang-cl only")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")

include(FetchContent)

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

function(poe_target name)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_compile_definitions(${name} PRIVATE UNICODE _UNICODE)
    target_compile_options(${name} PRIVATE /W4 /permissive- /utf-8)
endfunction()

set(POE_INPROC_SOURCES
    src/game/game.cpp
    src/game/pattern.cpp
    src/game/handle.cpp
    src/game/life.cpp
    src/game/player.cpp
    src/game/flask.cpp
    src/game/item.cpp
    src/game/activity.cpp
    src/game/buffs.cpp
    src/game/skills.cpp
    src/game/actions.cpp
    src/sim/flask_auto.cpp
    src/sim/skill_auto.cpp
    src/sim/explore_plan.cpp
    src/sim/explore.cpp
    src/sim/loot.cpp
    src/sim/mover.cpp
    src/sim/pilot.cpp
    src/sim/sim.cpp
    src/ui/hud.cpp
    src/ui/settings.cpp
    src/host/dllmain.cpp
    src/host/overlay.cpp
    src/host/crash.cpp
)

add_library(poe-inproc SHARED ${POE_INPROC_SOURCES})
set_target_properties(poe-inproc PROPERTIES
    PREFIX ""
    OUTPUT_NAME "poe-inproc"
)
poe_target(poe-inproc)
target_link_libraries(poe-inproc PRIVATE imgui minhook d3d11 d3d12 dxgi d3dcompiler dwmapi dbghelp)
target_include_directories(poe-inproc PRIVATE "${minhook_SOURCE_DIR}/include")
target_compile_options(poe-inproc PRIVATE /Zi)
target_link_options(poe-inproc PRIVATE /DEBUG)

add_executable(explore-plan-test src/sim/explore_plan.cpp src/sim/explore_plan_test.cpp)
poe_target(explore-plan-test)

# Plans a layout exported with poe_mem.py export-layout; see tools/render_route.py.
add_executable(explore-plan-cli src/sim/explore_plan.cpp src/sim/explore_plan_cli.cpp)
poe_target(explore-plan-cli)

add_executable(poe-load src/load.cpp)
poe_target(poe-load)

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
set(poe_inc "${CMAKE_SOURCE_DIR}/include")
foreach(src IN LISTS POE_INPROC_SOURCES)
    poe_cc_entry(entry "${src}" INCLUDES
        "${poe_inc}"
        "${imgui_SOURCE_DIR}"
        "${imgui_SOURCE_DIR}/backends"
        "${minhook_SOURCE_DIR}/include")
    string(APPEND poe_cc_entries "${entry},\n")
endforeach()
poe_cc_entry(entry src/load.cpp INCLUDES "${poe_inc}")
string(APPEND poe_cc_entries "${entry},\n")
poe_cc_entry(entry src/sim/explore_plan_test.cpp INCLUDES "${poe_inc}")
string(APPEND poe_cc_entries "${entry}\n")
file(WRITE "${CMAKE_BINARY_DIR}/compile_commands.json" "[\n${poe_cc_entries}]\n")
