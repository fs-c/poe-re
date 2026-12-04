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

# poe::kBuildId (include/build_id.hpp), from git at every build.
set(POE_BUILD_ID "${CMAKE_BINARY_DIR}/build_id.cpp")
add_custom_target(build-id
    COMMAND "${CMAKE_COMMAND}" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${POE_BUILD_ID}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_id.cmake"
    BYPRODUCTS "${POE_BUILD_ID}"
)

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
    src/sim/move_knowledge.cpp
    src/sim/skill_auto.cpp
    src/sim/trainer.cpp
    src/sim/resume.cpp
    src/sim/observer.cpp
    src/game/event_log.cpp
    src/game/json_line.cpp
    ${POE_BUILD_ID}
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
    src/game/census.cpp
    src/game/buffs.cpp
    src/game/skills.cpp
    src/game/stats.cpp
    src/game/actions.cpp
    src/game/game_ui.cpp
    ${POE_SIM_PURE_SOURCES}
    src/sim/mover.cpp
    src/sim/pilot.cpp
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
    tests/event_log_test.cpp
    tests/resume_test.cpp
)
add_executable(sim-test ${POE_TEST_SOURCES})
poe_target(sim-test)
target_include_directories(sim-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")

# Plans a layout exported with poe_mem.py export-layout; see tools/render_route.py.
set(POE_CLI_SOURCES src/sim/explore_plan.cpp src/sim/explore_plan_cli.cpp)
add_executable(explore-plan-cli ${POE_CLI_SOURCES})
poe_target(explore-plan-cli)

add_executable(poe-load src/load.cpp ${POE_BUILD_ID})
poe_target(poe-load)

foreach(target poe-inproc sim-test poe-load)
    add_dependencies(${target} build-id)
endforeach()
