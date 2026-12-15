# vise-skate.asi: EXPERIMENTAL GTA VI host layer for the SK8V skate runtime (docs/port-overview.md).
#
# Normally built by setup.ps1. By hand (a clean checkout builds: the plugin compiles NO game-derived data; since
# 2026-12-09 runtime-data it reads the card thumbnails, ramp models and park rails at run time from the files the
# setup's generators write to generated/data/*.bin, installed to bin\plugins\skate\data\, src/skate_data.cpp):
#   cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DVISE_SDK_DIR=<VISE>/sdk/include
#   cmake --build build --config Release
# Output: build\Release\vise-skate.asi (+ vise-skate.ini beside it).
# The runtime (SkateVRuntime.dll) is built from runtime/ with cargo (setup.ps1 step 2); this plugin loads it at run time.

cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED PROJECT_NAME)
    project(vise_skate LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

if(NOT WIN32)
    return()
endif()

# VISE SDK headers (vise.h, vise_game.hpp): <VISE checkout>/sdk/include. Default: a VISE checkout beside this repo.
set(VISE_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../VISE/sdk/include" CACHE PATH "VISE sdk/include folder")
# The runtime's C ABI header skatev_runtime.h (SK8V's, with the GTA VI port exports; Apache-2.0): vendored in runtime/include.
set(SK8V_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include" CACHE PATH "folder holding skatev_runtime.h (default: runtime/include)")
if(NOT TARGET vise::sdk AND NOT EXISTS "${VISE_SDK_DIR}/vise.h")
    message(FATAL_ERROR "vise.h not found in VISE_SDK_DIR='${VISE_SDK_DIR}' (set -DVISE_SDK_DIR=<VISE>/sdk/include)")
endif()
if(NOT EXISTS "${SK8V_INCLUDE_DIR}/skatev_runtime.h")
    message(FATAL_ERROR "skatev_runtime.h not found in ${SK8V_INCLUDE_DIR} (runtime/include of this repository)")
endif()

# setup.ps1 output folder (game-derived, never committed). The plugin does not include anything from it (2026-12-09
# runtime-data); only the tests read the generators' reference headers in generated/include (VISE_SKATE_REFERENCE_DIR).
set(VISE_SKATE_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "setup.ps1 output folder")

if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(vise_skate_asi SHARED
    src/plugin_entry.cpp
    src/skeleton.cpp
    src/pose.cpp
    src/board.cpp
    src/camera.cpp
    src/controls.cpp
    src/audio_out.cpp
    src/world_walls.cpp     # 0.4.0 (2026-12-08): wall quads for the host world
    src/world_fine.cpp      # 0.6.0 (2026-12-08): fine local heightfield (stairs, curbs, ramps)
    src/world_rails.cpp     # 2026-12-08: skate park rails as thin boxes (PORT.md section 18)
    src/edges_core.cpp      # 2026-12-09 automesh: second-pass edges, pure part (also tools/automesh/edges_harness)
    src/rail_clearance.cpp  # 2026-12-09 clearfast: rail clearance pass, pure part (worker threads; also tools/clearance/clearance_harness)
    src/world_edges.cpp     # 2026-12-09 automesh: second-pass edges, probes + rails hand-off
    src/world_dynamic.cpp   # 0.4.0 (2026-12-08): cars / peds as dynamic bodies
    src/entity_bounds.cpp   # 2026-12-09 entity bounds: exact car / prop templates, object scan, entity rails
    src/aim_mark.cpp        # 2026-12-09 dynobj: Review page aim cursor + mark objects as solid
    src/reactions.cpp       # 2026-12-09 reactions (0.9.0): ped ragdoll + push, car impulses (PORT.md section 32)
    src/marker.cpp          # 0.5.0 (2026-12-08): session-marker tile + teleport follow
    src/skate_ui.cpp        # 0.5.0 (2026-12-08): marker hint, Back+LB list menu, skate park teleport
    src/teleports.cpp       # 2026-12-10 (user): saved teleports (X saves, B deletes)
    src/quickmenu.cpp       # 2026-12-09 quickmenu: hold-LB quick menu + boosts
    src/pad_menu.cpp        # 2026-12-09 padmenu: the gamepad card (LB held: pages, d-pad / A / B)
    src/hud_overlay.cpp     # 0.7.0 (2026-12-08): d-pad legend overlay window (GDI + UpdateLayeredWindow)
    src/trick_hud.cpp       # 2026-12-08: Skate 3 trick display (scorer labels, Skate 3 fonts; painted by the overlay)
    src/perf.cpp            # 0.8.0 (2026-12-08): FPS profile
    src/transition.cpp      # 2026-12-09 transition: start / stop timing (PORT.md section 33)
    src/world_bake.cpp      # 0.8.0 (2026-12-08): baked area cache
    src/world_cache.cpp     # 2026-12-09 worldcache: exact map collision tiles from the offline world cache (PORT.md section 44)
    src/bake_tool.cpp       # 2026-12-08: aimed / detail / marks bake tooling (PORT.md section 23)
    src/log_panel.cpp       # 2026-12-08: in-game log panel (tails vise.log on the overlay thread)
    src/bake_panel.cpp      # 2026-12-08: bake progress panel (painted by the overlay thread)
    src/bake_clean.cpp      # 0.8.5 (2026-12-08): bake-time bad-triangle drop + cell file cleanup (PORT.md section 27)
    src/cloth.cpp           # 0.8.8 (2026-12-09): clothes / hat diag, prop hide (PORT.md section 29)
    src/secmo.cpp           # 2026-12-09 anim-review: secondary-motion stage diag (read-only)
    src/ainj.cpp            # 2026-12-09 anim-inject: placement vs the anim batch (diag, hook / matrix placement)
    src/bonewatch.cpp       # 2026-12-09 bone watch: hardware watchpoints on a garment bone
    src/garments.cpp        # 2026-12-09 garments: linked skeletons, palette hook, full-bone write diag (PORT.md section 46)
    src/collision_view.cpp  # 0.8.5 (2026-12-08): collision view selection / projection on the overlay thread
    src/object_rails.cpp    # 2026-12-09 rail-editor: user-authored rails / collision per world object
    src/ramps.cpp           # 2026-12-09 ramps: placeable ramps / ledges / rails (static host-world triangles)
    src/forge.cpp           # 2026-12-09 forge: controller park editor (free camera, palette, grab / place)
    src/skate_data.cpp      # 2026-12-09 runtime-data: thumbnails / ramp models / park rails read from data_dir at startup
    src/test_bridge.cpp     # 2026-12-10 test bridge: local pipe for test tools (ini test_bridge=1, default off)
    src/stats.cpp           # 2026-12-11 live stats: one JSON record a second for tools/debug-view (writer thread)
    src/world_freeze.cpp    # the world stops while a replay plays
    src/world_replay.cpp    # the nearby traffic replays with the skater
)

if(TARGET vise::sdk)
    target_link_libraries(vise_skate_asi PRIVATE vise::sdk)
else()
    target_include_directories(vise_skate_asi PRIVATE "${VISE_SDK_DIR}")
endif()
target_include_directories(vise_skate_asi PRIVATE "${SK8V_INCLUDE_DIR}")  # no generated/ include path (runtime-data)
# 2026-12-09 worldcache: the tiles are compressed with the Windows Compression API (cabinet.dll, Windows 8+)
target_link_libraries(vise_skate_asi PRIVATE Cabinet)

set_target_properties(vise_skate_asi PROPERTIES
    PREFIX ""
    OUTPUT_NAME "vise-skate"
    SUFFIX ".asi"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

target_compile_definitions(vise_skate_asi PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_features(vise_skate_asi PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_skate_asi PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

# 2026-12-09 rail-editor: standalone checks of object_rails_core.hpp (no VISE, no game): -DVISE_SKATE_TESTS=ON
option(VISE_SKATE_TESTS "Build vise-skate's standalone tests" OFF)
if(VISE_SKATE_TESTS)
    enable_testing()
    # These standalone checks use assert, including in Release builds.
    foreach(check IN ITEMS replay_controller_test park_editor_test flight_test replay_mouse_test
                           replay_pacing_test park_scale_test replay_quarter_test replay_sound_test
                           world_freeze_test world_replay_test)
        add_executable(${check} tests/${check}.cpp)
        target_compile_features(${check} PRIVATE cxx_std_20)
        target_include_directories(${check} PRIVATE src "${SK8V_INCLUDE_DIR}")
        target_compile_definitions(${check} PRIVATE NOMINMAX)
        if(MSVC)
            target_compile_options(${check} PRIVATE /UNDEBUG /EHsc /utf-8)
        else()
            target_compile_options(${check} PRIVATE -UNDEBUG)
        endif()
        target_link_libraries(${check} PRIVATE user32)
        add_test(NAME ${check} COMMAND ${check})
    endforeach()

    # 2026-12-09 runtime-data: the plugin's data file loader (src/skate_data.cpp) on synthetic files and, with
    # generated/data present, on the real files compared entry by entry with the generators' reference headers
    set(VISE_SKATE_REFERENCE_DIR "${VISE_SKATE_GENERATED_DIR}/include" CACHE PATH
        "generators' reference headers (*_data.hpp) for skate_data_test; never used by the plugin")
    add_executable(skate_data_test tests/skate_data_test.cpp src/skate_data.cpp)
    target_compile_features(skate_data_test PRIVATE cxx_std_20)
    if(EXISTS "${VISE_SKATE_REFERENCE_DIR}/ramp_models_data.hpp" AND EXISTS "${VISE_SKATE_REFERENCE_DIR}/skate_previews_data.hpp"
       AND EXISTS "${VISE_SKATE_REFERENCE_DIR}/park_rails_data.hpp")
        target_include_directories(skate_data_test PRIVATE "${VISE_SKATE_REFERENCE_DIR}")
        target_compile_definitions(skate_data_test PRIVATE VISE_SKATE_HAVE_REFERENCE=1)
    endif()
    if(MSVC)
        target_compile_options(skate_data_test PRIVATE /W4 /permissive- /utf-8 /EHsc /bigobj)
    endif()
    add_test(NAME skate_data_selftest COMMAND skate_data_test)
    if(EXISTS "${VISE_SKATE_GENERATED_DIR}/data/ramp_models.bin")
        add_test(NAME skate_data_files COMMAND skate_data_test "${VISE_SKATE_GENERATED_DIR}/data")
    endif()
    add_executable(object_rails_test tests/object_rails_test.cpp)
    target_compile_features(object_rails_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(object_rails_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-09 worldcache: SKWC tile parser + coverage index (world_cache_core.hpp) on synthetic and real tiles
    add_executable(world_cache_test tests/world_cache_test.cpp)
    target_compile_features(world_cache_test PRIVATE cxx_std_20)
    target_include_directories(world_cache_test PRIVATE "${SK8V_INCLUDE_DIR}")
    target_compile_definitions(world_cache_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(world_cache_test PRIVATE Cabinet)
    if(MSVC)
        target_compile_options(world_cache_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-09 dynbounds: ped body parts (ped_shapes_core.hpp) from two dumped live poses
    add_executable(ped_shapes_test tests/ped_shapes_test.cpp)
    target_compile_features(ped_shapes_test PRIVATE cxx_std_20)
    target_include_directories(ped_shapes_test PRIVATE "${SK8V_INCLUDE_DIR}")
    if(MSVC)
        target_compile_options(ped_shapes_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-09 (user): skater / board collision wireframes (shape_lines_core.hpp)
    add_executable(shape_lines_test tests/shape_lines_test.cpp)
    target_compile_features(shape_lines_test PRIVATE cxx_std_20)
    target_include_directories(shape_lines_test PRIVATE "${SK8V_INCLUDE_DIR}")
    if(MSVC)
        target_compile_options(shape_lines_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-10 (user): skater body collision Auto / On / Off -> world collision mask (auto_coll.hpp)
    add_executable(auto_coll_test tests/auto_coll_test.cpp)
    target_compile_features(auto_coll_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(auto_coll_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-10 (user): mover / fixed / prop tiers by model name, pose deltas, derived turn speed (mover_core.hpp)
    add_test(NAME auto_coll_test COMMAND auto_coll_test)

    add_executable(mover_core_test tests/mover_core_test.cpp)
    target_compile_features(mover_core_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(mover_core_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    # 2026-12-14 (owner) bridges as world collision with a cached pose (bridge_sites_core.hpp)
    add_executable(bridge_sites_test tests/bridge_sites_test.cpp)
    target_compile_features(bridge_sites_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(bridge_sites_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    add_test(NAME bridge_sites_test COMMAND bridge_sites_test)
    # 2026-12-11 bnd_props_all load gate (prop_gate.hpp)
    add_executable(prop_gate_test tests/prop_gate_test.cpp)
    target_compile_features(prop_gate_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(prop_gate_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    add_test(NAME prop_gate_test COMMAND prop_gate_test)
    # 2026-12-11 fall guard decision: boosted jumps, ceilings, real fall-throughs (fall_guard_core.hpp)
    add_executable(fall_guard_test tests/fall_guard_test.cpp)
    target_compile_features(fall_guard_test PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(fall_guard_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    add_test(NAME fall_guard_test COMMAND fall_guard_test)
    # 2026-12-10 test bridge: pad names, pad / native argument parsing, pad merge (test_bridge_core.hpp)
    add_executable(test_bridge_test tests/test_bridge_test.cpp)
    target_compile_features(test_bridge_test PRIVATE cxx_std_20)
    target_include_directories(test_bridge_test PRIVATE "${SK8V_INCLUDE_DIR}")
    if(MSVC)
        target_compile_options(test_bridge_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    add_test(NAME test_bridge_test COMMAND test_bridge_test)
    # 2026-12-11 live stats: the record's JSON, the writer's file, and what a submit costs the tick (stats.cpp)
    add_executable(stats_test tests/stats_test.cpp src/stats.cpp)
    target_compile_features(stats_test PRIVATE cxx_std_20)
    target_include_directories(stats_test PRIVATE "${SK8V_INCLUDE_DIR}")
    if(MSVC)
        target_compile_options(stats_test PRIVATE /W4 /permissive- /utf-8 /EHsc)
    endif()
    add_test(NAME stats_test COMMAND stats_test)
endif()

add_custom_command(TARGET vise_skate_asi POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/vise-skate.ini"
        "$<TARGET_FILE_DIR:vise_skate_asi>/vise-skate.ini"
)
