cmake_minimum_required(VERSION 3.20)
project(poe-re LANGUAGES C CXX)

# The overlay and its loader are Windows code and rely on MSVC structured
# exception handling (__try): MSVC or clang-cl. Any other compiler builds what
# has no game in it: sim-test and explore-plan-cli (the `native` preset).
set(POE_OVERLAY ${MSVC})

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")

if (POE_OVERLAY)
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
endif()

find_package(Threads REQUIRED)

function(poe_target name)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_link_libraries(${name} PRIVATE Threads::Threads)
    if (MSVC)
        target_compile_definitions(${name} PRIVATE UNICODE _UNICODE)
        target_compile_options(${name} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    endif()
endfunction()

# poe::kBuildId (include/build_id.hpp), from git at every build.
set(POE_BUILD_ID "${CMAKE_BINARY_DIR}/build_id.cpp")
add_custom_target(build-id
    COMMAND "${CMAKE_COMMAND}" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${POE_BUILD_ID}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_id.cmake"
    BYPRODUCTS "${POE_BUILD_ID}"
)

# "Pure" doesn't depend on Windows or on the game running.
add_custom_target(check-pure
    COMMAND "${CMAKE_COMMAND}" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_pure.cmake"
    COMMENT "Checking that the pure part includes nothing of the game"
)

add_library(poe-core STATIC
    src/base/event_log.cpp
    src/base/json_line.cpp
    src/model/skills.cpp
    src/sim/activate.cpp
    src/sim/auto_play.cpp
    src/sim/belief_check.cpp
    src/sim/combat.cpp
    src/sim/config.cpp
    src/sim/core.cpp
    src/sim/decide.cpp
    src/sim/door.cpp
    src/sim/explore.cpp
    src/sim/explore_plan.cpp
    src/sim/flask_auto.cpp
    src/sim/frame_log.cpp
    src/sim/keep_up.cpp
    src/sim/loot.cpp
    src/sim/move_knowledge.cpp
    src/sim/mover.cpp
    src/sim/observer.cpp
    src/sim/pilot.cpp
    src/sim/resume.cpp
    src/sim/skill_auto.cpp
    src/sim/trainer.cpp
    ${POE_BUILD_ID}
)
poe_target(poe-core)
target_include_directories(poe-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(poe-core PUBLIC Threads::Threads)
add_dependencies(poe-core build-id check-pure)

if (POE_OVERLAY)
set(POE_INPROC_SOURCES
    src/game/game.cpp
    src/base/event_log_win.cpp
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
    src/app/sim.cpp
    src/ui/panel.cpp
    src/ui/map.cpp
    src/ui/world.cpp
    src/ui/settings.cpp
    src/host/dllmain.cpp
    src/host/overlay.cpp
    src/host/hooks.cpp
    src/host/tick.cpp
    src/host/present.cpp
    src/host/dx11.cpp
    src/host/dx12.cpp
    src/host/input.cpp
    src/host/crash.cpp
)

add_library(poe-inproc SHARED ${POE_INPROC_SOURCES})
set_target_properties(poe-inproc PROPERTIES
    PREFIX ""
    OUTPUT_NAME "poe-inproc"
)
poe_target(poe-inproc)
target_link_libraries(poe-inproc PRIVATE poe-core imgui minhook d3d11 d3d12 dxgi d3dcompiler dwmapi dbghelp)
target_include_directories(poe-inproc PRIVATE "${minhook_SOURCE_DIR}/include")
target_compile_options(poe-inproc PRIVATE /Zi)
target_link_options(poe-inproc PRIVATE /DEBUG)

add_executable(poe-load src/load.cpp ${POE_BUILD_ID})
poe_target(poe-load)
add_dependencies(poe-inproc build-id)
add_dependencies(poe-load build-id)
endif()

set(POE_TEST_SOURCES
    tests/main.cpp
    tests/toy_world.cpp
    tests/auto_play_test.cpp
    tests/explore_plan_test.cpp
    tests/frame_log_test.cpp
    tests/automation_test.cpp
    tests/belief_test.cpp
    tests/decide_test.cpp
    tests/event_log_test.cpp
    tests/resume_test.cpp
)
add_executable(sim-test ${POE_TEST_SOURCES})
poe_target(sim-test)
target_link_libraries(sim-test PRIVATE poe-core)
target_include_directories(sim-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
if (NOT POE_OVERLAY)
    # The exported layouts are here to play on; the guest has only the build.
    target_compile_definitions(sim-test PRIVATE
        POE_LAYOUTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/layouts")
endif()
enable_testing()
add_test(NAME sim COMMAND sim-test)

# Measures the beliefs about the game (sim/beliefs.hpp) from the frames in an
# event log; see tools/beliefs.sh.
add_executable(belief-check src/sim/belief_check_cli.cpp)
poe_target(belief-check)
target_link_libraries(belief-check PRIVATE poe-core)

# Plans a layout exported with poe_mem.py export-layout; see tools/render_route.py.
add_executable(explore-plan-cli src/sim/explore_plan_cli.cpp)
poe_target(explore-plan-cli)
target_link_libraries(explore-plan-cli PRIVATE poe-core)
if (MSVC)
    # std::fopen, as everywhere else it builds.
    target_compile_definitions(explore-plan-cli PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
