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

# Pure logic, no game reads: also built into the test and the planner CLI.
set(POE_SIM_PURE_SOURCES
    src/sim/activate.cpp
    src/sim/combat.cpp
    src/sim/config.cpp
    src/sim/decide.cpp
    src/sim/door.cpp
    src/sim/explore.cpp
    src/sim/explore_plan.cpp
    src/sim/flask_auto.cpp
    src/sim/keep_up.cpp
    src/sim/loot.cpp
    src/sim/skill_auto.cpp
)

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
    ${POE_SIM_PURE_SOURCES}
    src/sim/mover.cpp
    src/sim/pilot.cpp
    src/sim/recorder.cpp
    src/sim/sim.cpp
    src/ui/panel.cpp
    src/ui/map.cpp
    src/ui/world.cpp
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

set(POE_TEST_SOURCES
    ${POE_SIM_PURE_SOURCES}
    tests/main.cpp
    tests/explore_plan_test.cpp
    tests/automation_test.cpp
    tests/decide_test.cpp
)
add_executable(sim-test ${POE_TEST_SOURCES})
poe_target(sim-test)
target_include_directories(sim-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")

# Plans a layout exported with poe_mem.py export-layout; see tools/render_route.py.
set(POE_CLI_SOURCES src/sim/explore_plan.cpp src/sim/explore_plan_cli.cpp)
add_executable(explore-plan-cli ${POE_CLI_SOURCES})
poe_target(explore-plan-cli)

add_executable(poe-load src/load.cpp)
poe_target(poe-load)

# Visual Studio does not write compile_commands.json. Emit one for clangd.
function(poe_cc_path out path)
    cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE abs)
    cmake_path(CONVERT "${abs}" TO_CMAKE_PATH_LIST abs)
    set(${out} "${abs}" PARENT_SCOPE)
endfunction()

set(poe_cc_includes
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/tests"
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
    "${minhook_SOURCE_DIR}/include")
set(poe_cc_args "\"clang\",\"--target=x86_64-pc-windows-msvc\",\"-std=c++20\",\"-fms-extensions\",\"-fms-compatibility\",\"-DUNICODE\",\"-D_UNICODE\",\"-DWIN32_LEAN_AND_MEAN\",\"-DNOMINMAX\"")
foreach(inc IN LISTS poe_cc_includes)
    poe_cc_path(inc_abs "${inc}")
    string(APPEND poe_cc_args ",\"-I${inc_abs}\"")
endforeach()
set(poe_cc_sources ${POE_INPROC_SOURCES} ${POE_TEST_SOURCES} ${POE_CLI_SOURCES} src/load.cpp)
list(REMOVE_DUPLICATES poe_cc_sources)
poe_cc_path(poe_cc_dir "${CMAKE_BINARY_DIR}")
set(poe_cc_entries "")
foreach(src IN LISTS poe_cc_sources)
    poe_cc_path(abs "${src}")
    if (poe_cc_entries)
        string(APPEND poe_cc_entries ",\n")
    endif()
    string(APPEND poe_cc_entries "  {\"directory\": \"${poe_cc_dir}\", \"file\": \"${abs}\", \"arguments\": [${poe_cc_args},\"-c\",\"${abs}\"]}")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/compile_commands.json" "[\n${poe_cc_entries}\n]\n")
