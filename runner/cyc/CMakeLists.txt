cmake_minimum_required(VERSION 3.20)
project(nesrecomp_cyc C CXX)

# Standalone build of the pieces that need no generated code:
#   cyc_oracle       TriCNES's complete machine (the reference)
#   cyc_interp       NESRecomp's CPU on the interpreter alone, for any NROM ROM
#   cyc_helper_test  exhaustive check of the cpu6502.h operation helpers
#   cyc_fds_disk_test  FDS media parser/stream contracts (common/nes_fds.h) and
#                    disk save file / Mesen .ips contracts (common/nes_fds_save.h)
#                    over fixtures written by tools/cyc/fds_fixtures.py
#   cyc_fds_saves    disk saves across processes (tools/cyc/test_cyc_fds_saves.py)
#   cyc_fds_board_test FDS RAM Adapter/drive contracts and a synthetic BIOS
#                    (tools/cyc/fds_board_fixtures.py) on the whole machine
#   cyc_ramview_test compiled RAM views never run stale code (builds the
#                    recompiler and a synthetic self-modifying FDS program)
#   cyc_fds_audio_test the FDS sound unit against an independent model and in
#                    rendered PCM (builds synthetic FDS sound programs)
#   cyc_fds_hle_plan_test the FDS HLE plan (common/nes_fds_hle.h)
#   cyc_fds_hle_test the FDS HLE tier on the whole machine: auto swap and fast
#                    load with a synthetic BIOS and multi-side disks
#   cyc_console_audio_test / cyc_console_audio_pcm  the console output stage
#                    (nes / famicom): defaults, responses, pinned renders
#   cyc_disk_action_test  the two-press Disk action's state machine
#   cyc_input_test   the window's input actions, bindings and config.ini
#                    (needs SDL2 for key and controller names; no window)
#   cyc_window_run   the window over its TCP server, hidden, dummy video driver:
#                    bindings, the Disk action and toast, the controller, the
#                    menu (with recomp-ui), HLE settings, dev vs production
#   cyc_replay       the always-on diagnostic replay: a hidden window records
#                    segments, headless playback matches every frame's hashes
#   cyc_disk_action_run  the Disk action on the whole machine (cyc_interp):
#                    swaps, peeks, time-outs, cycling, and the toast never in
#                    --hash-out / --frame-log / screenshots
# Tests that build a generated program use this build's toolchain
# (nested_build.json below, tools/cyc/nested_build.py).
# Game projects use runner/cyc/cyc.cmake instead.

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

include(${CMAKE_CURRENT_SOURCE_DIR}/cyc.cmake)

nesrecomp_cyc_add_oracle(cyc_oracle)

add_executable(cyc_interp ${NESRECOMP_CYC_SOURCES} cyc_native_none.c)
target_compile_definitions(cyc_interp PRIVATE CYC_HOST_EXTRAS_STRONG=1)
target_include_directories(cyc_interp PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_interp PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_interp PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(cyc_helper_test ${NESRECOMP_CYC_HELPER_TEST_SOURCES})
target_include_directories(cyc_helper_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
enable_testing()
add_test(NAME cyc_helper_test COMMAND cyc_helper_test)

add_executable(cyc_ppu_kernel_test tests/ppu_kernel_selftest.c tests/ppu_kernel_portable.c)
target_include_directories(cyc_ppu_kernel_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
add_test(NAME cyc_ppu_kernel_test COMMAND cyc_ppu_kernel_test)

add_executable(cyc_hdpack_state_test tests/hdpack_state_selftest.c)
add_test(NAME cyc_hdpack_state_test COMMAND cyc_hdpack_state_test)

foreach(kind candidate reference)
    add_executable(cyc_hdpack_plan_${kind} tests/hdpack_plan_probe.c)
    target_include_directories(cyc_hdpack_plan_${kind} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/../src ${CMAKE_CURRENT_SOURCE_DIR}/../external)
endforeach()
target_compile_definitions(cyc_hdpack_plan_reference PRIVATE NESRECOMP_HDPACK_PLAN_REFERENCE=1)
add_test(NAME cyc_hdpack_plans COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_hdpack_plan.py
    --reference $<TARGET_FILE:cyc_hdpack_plan_reference>
    --candidate $<TARGET_FILE:cyc_hdpack_plan_candidate>)

# Every cartridge board source; each test that links the boards uses this list.
set(CYC_TEST_BOARD_SOURCES hw_mapper.c hw_fds.c hw_fds_audio.c hw_fds_hle.c vendor/emu2413/emu2413.c)

add_executable(cyc_mapper_test mapper_test.c ${CYC_TEST_BOARD_SOURCES} cyc_ring.c cyc_trace.c)
target_link_libraries(cyc_mapper_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
target_include_directories(cyc_mapper_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
add_test(NAME cyc_mapper_test COMMAND cyc_mapper_test)

add_executable(cyc_cart_header_test cart_header_test.c)
add_test(NAME cyc_cart_header_test COMMAND cyc_cart_header_test)

# The FDS HLE tier's pure decisions (common/nes_fds_hle.h): request parsing,
# source precedence, the plan over every request x capability, disk-ID matching.
add_executable(cyc_fds_hle_plan_test fds_hle_plan_test.c)
add_test(NAME cyc_fds_hle_plan_test COMMAND cyc_fds_hle_plan_test)

# The player's Disk action (cyc_disk_action.h): peek, swap, time-out, cycling,
# retargeting, a swap behind a disk write, an empty drive, the menu's choice.
add_executable(cyc_disk_action_test disk_action_test.c cyc_disk_action.c)
if(MSVC)
    target_compile_definitions(cyc_disk_action_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_disk_action_test COMMAND cyc_disk_action_test)

add_executable(cyc_frame_pacing_test frame_pacing_test.c)
add_test(NAME cyc_frame_pacing_test COMMAND cyc_frame_pacing_test)

# The window's input actions and their persistence (cyc_input.h, cyc_settings.h).
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
add_test(NAME cyc_bad_game_config COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_bad_game_config.py" --compiler $<TARGET_FILE:NESRecomp>)
add_test(NAME cyc_backend_default COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_backend_default.py" --recompiler $<TARGET_FILE:NESRecomp>)
list(APPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../external/SDL2/cmake")
find_package(SDL2 CONFIG QUIET)
if(SDL2_FOUND)
    foreach(kind retained fallback)
        add_executable(cyc_voxel_${kind}_test tests/voxel_retained_test.c)
        target_include_directories(cyc_voxel_${kind}_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
            ${CMAKE_CURRENT_SOURCE_DIR}/../include)
        target_compile_definitions(cyc_voxel_${kind}_test PRIVATE NESRECOMP_CYCLE_PRESENTATION SDL_MAIN_HANDLED)
        target_link_libraries(cyc_voxel_${kind}_test PRIVATE SDL2::SDL2)
        if(UNIX)
            target_link_libraries(cyc_voxel_${kind}_test PRIVATE m)
        endif()
        add_test(NAME cyc_voxel_${kind}_test COMMAND cyc_voxel_${kind}_test)
    endforeach()
    target_compile_definitions(cyc_voxel_retained_test PRIVATE NESRECOMP_VOXEL_RETAINED_TERRAIN=1)
    add_executable(cyc_rb_digest_test tests/rb_digest_selftest.c tests/rb_digest_stubs.c cyc_rb_state.c ../src/netplay/nes_netplay_identity.c)
    target_include_directories(cyc_rb_digest_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_rb_digest_test PRIVATE SDL2::SDL2)
    if(WIN32)
        add_custom_command(TARGET cyc_rb_digest_test POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:cyc_rb_digest_test>)
    endif()
    add_test(NAME cyc_rb_digest_test COMMAND cyc_rb_digest_test)
    include("${CMAKE_CURRENT_SOURCE_DIR}/hdpack.cmake")
    add_executable(cyc_hdpack_probe ${NESRECOMP_CYC_SOURCES} cyc_native_none.c hdpack_probe.c cyc_presentation.c)
    target_compile_definitions(cyc_hdpack_probe PRIVATE NESRECOMP_HDPACK_LAYER_PLANS=1)
    target_include_directories(cyc_hdpack_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_hdpack_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    if(MSVC)
        target_compile_definitions(cyc_hdpack_probe PRIVATE _CRT_SECURE_NO_WARNINGS SDL_MAIN_HANDLED)
    endif()
    nesrecomp_cyc_enable_sdl(cyc_hdpack_probe NO_DEV_UI)
    nesrecomp_cyc_enable_hdpack(cyc_hdpack_probe)
    set(NESRECOMP_HDPACK_TEST_ARGS "")
    if(NESRECOMP_PPU_IMPL STREQUAL "FRAME")
        set(NESRECOMP_HDPACK_TEST_ARGS --native-picture)
    endif()
    add_test(NAME cyc_hdpack COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_hdpack.py"
        --host $<TARGET_FILE:cyc_hdpack_probe> --out "${CMAKE_CURRENT_BINARY_DIR}/hdpack-test" ${NESRECOMP_HDPACK_TEST_ARGS})
    add_test(NAME cyc_hdpack_window COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_hdpack_window.py"
        --host $<TARGET_FILE:cyc_hdpack_probe> --out "${CMAKE_CURRENT_BINARY_DIR}/hdpack-window-test")
    add_executable(cyc_input_test input_test.c cyc_input.c cyc_settings.c)
    target_include_directories(cyc_input_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_input_test PRIVATE SDL2::SDL2)
    target_compile_definitions(cyc_input_test PRIVATE SDL_MAIN_HANDLED NESRECOMP_CYCLE_HDPACK=1)
    if(MSVC)
        target_compile_definitions(cyc_input_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(WIN32)
        add_custom_command(TARGET cyc_input_test POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:cyc_input_test>)
    endif()
    add_test(NAME cyc_input_test COMMAND cyc_input_test ${CMAKE_CURRENT_BINARY_DIR})
    add_executable(cyc_input_four_test input_test.c cyc_input.c cyc_settings.c)
    target_include_directories(cyc_input_four_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_input_four_test PRIVATE SDL2::SDL2)
    target_compile_definitions(cyc_input_four_test PRIVATE SDL_MAIN_HANDLED CYC_INPUT_PLAYERS=4 _CRT_SECURE_NO_WARNINGS NESRECOMP_CYCLE_HDPACK=1)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/input-four")
    add_test(NAME cyc_input_four_test COMMAND cyc_input_four_test "${CMAKE_CURRENT_BINARY_DIR}/input-four")
    # The window itself, on the standalone interpreter host: production and dev
    # builds, driven over TCP on a hidden window, SDL dummy video (never the desktop)
    # by tools/cyc/test_cyc_window.py. -DNESRECOMP_RECOMP_UI=<recomp-ui> adds the
    # runtime menu (and its checks) to the production one.
    set(NESRECOMP_RECOMP_UI "" CACHE STRING "recomp-ui checkout for cyc_window's runtime menu (optional)")
    add_executable(cyc_window ${NESRECOMP_CYC_SOURCES} cyc_native_none.c)
    add_executable(cyc_window_dev ${NESRECOMP_CYC_SOURCES} cyc_native_none.c)
    foreach(t cyc_window cyc_window_dev)
        target_include_directories(${t} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
        target_link_libraries(${t} PRIVATE ${NESRECOMP_CYC_LIBRARIES})
        if(WIN32)
            target_compile_definitions(${t} PRIVATE CYC_HOST_EXTRAS_STRONG=1)
        endif()
        if(MSVC)
            target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
    endforeach()
    nesrecomp_cyc_enable_sdl(cyc_window NO_DEV_UI)
    nesrecomp_cyc_enable_sdl(cyc_window_dev DEV_UI)
    set(window_ui "")
    if(NESRECOMP_RECOMP_UI)
        include("${NESRECOMP_RECOMP_UI}/recomp_ui.cmake")
        nesrecomp_cyc_enable_recomp_ui(cyc_window)
        set(window_ui --recomp-ui)
        # The host's side of the launcher against a scripted launcher: what it
        # hands over, and every edit coming back into config.ini.
        foreach(t cyc_ui_launcher_test cyc_ui_launcher_hd_test)
        add_executable(${t} ui_launcher_test.c cyc_ui_launcher.c cyc_settings.c cyc_input.c cyc_diagnostics.c
            cyc_fds_bios.c)
        target_include_directories(${t} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
            "${NESRECOMP_RECOMP_UI}/src" "${NESRECOMP_RECOMP_UI}/src/common")
        target_link_libraries(${t} PRIVATE SDL2::SDL2)
        target_compile_definitions(${t} PRIVATE SDL_MAIN_HANDLED _CRT_SECURE_NO_WARNINGS
            "CYC_GAME_PASSWORD_SAVE=\"test-password.srm\"" "CYC_GAME_PASSWORD_SAVE_LABEL=\"Mantra\""
            "CYC_LAUNCHER_ROM_SHA256=\"ab00000000000000000000000000000000000000000000000000000000000001\"")
        if(WIN32)
            add_custom_command(TARGET ${t} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:${t}>)
        endif()
        add_test(NAME ${t} COMMAND ${t} ${CMAKE_CURRENT_BINARY_DIR})
        endforeach()
        target_compile_definitions(cyc_ui_launcher_hd_test PRIVATE NESRECOMP_CYCLE_HDPACK)
    endif()
    add_test(NAME cyc_window_run
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_window.py
                --window $<TARGET_FILE:cyc_window> --dev-window $<TARGET_FILE:cyc_window_dev> ${window_ui}
                --out ${CMAKE_CURRENT_BINARY_DIR}/window_run)
    set_tests_properties(cyc_window_run PROPERTIES TIMEOUT 900)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT APPLE AND NOT MSVC)
        set(interpolation_sources ${NESRECOMP_CYC_SOURCES})
        list(REMOVE_ITEM interpolation_sources "${CMAKE_CURRENT_SOURCE_DIR}/cyc_host_extras_none.c")
        add_executable(cyc_window_interpolation ${interpolation_sources}
            cyc_native_none.c tests/interpolation_host.c)
        target_include_directories(cyc_window_interpolation PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
        target_link_libraries(cyc_window_interpolation PRIVATE ${NESRECOMP_CYC_LIBRARIES})
        target_link_options(cyc_window_interpolation PRIVATE
            "-Wl,--wrap=cyc_run_frame" "-Wl,--wrap=cyc_zapper_state")
        nesrecomp_cyc_enable_sdl(cyc_window_interpolation NO_DEV_UI)
        add_test(NAME cyc_window_interpolation_run COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_window.py
            --window $<TARGET_FILE:cyc_window> --dev-window $<TARGET_FILE:cyc_window_dev>
            --interpolation-window $<TARGET_FILE:cyc_window_interpolation> --interpolation-only
            --out ${CMAKE_CURRENT_BINARY_DIR}/window_interpolation)
        set_tests_properties(cyc_window_interpolation_run PROPERTIES TIMEOUT 120)
    endif()
    # The always-on diagnostic replay (cyc_replay.h): a hidden window records,
    # tools/cyc/replay_diagnostic.py replays headless with exact per-frame hash
    # equality, across a mid-session state load and segment rollovers; corrupted
    # input / hashes / program / a half-finished frame are each detected.
    add_test(NAME cyc_replay
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_replay.py
                --window $<TARGET_FILE:cyc_window> --out ${CMAKE_CURRENT_BINARY_DIR}/replay_test)
    set_tests_properties(cyc_replay PROPERTIES TIMEOUT 900)
    if(NESRECOMP_RECOMP_UI)
        # The same window built the way a title with mods is (MODS GAME_ID): the
        # framework's "Replay capture" package is staged beside it and the replay
        # recorder follows the Mods selection (cyc_replay.h Control). The test
        # image is the synthetic program of test_cyc_replay.py; its payload CRC32
        # is the mod target.
        execute_process(COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_replay.py
            --rom-crc32 OUTPUT_VARIABLE replay_mod_crc OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE replay_mod_rc)
        if(NOT replay_mod_rc EQUAL 0)
            message(FATAL_ERROR "test_cyc_replay.py --rom-crc32 failed")
        endif()
        add_executable(cyc_window_mods ${NESRECOMP_CYC_SOURCES} cyc_native_none.c
            ${CMAKE_CURRENT_SOURCE_DIR}/../src/mod_runtime.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../src/crc32.c)
        target_include_directories(cyc_window_mods PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
            ${CMAKE_CURRENT_SOURCE_DIR}/../include)
        target_link_libraries(cyc_window_mods PRIVATE ${NESRECOMP_CYC_LIBRARIES})
        target_compile_features(cyc_window_mods PRIVATE cxx_std_17)
        if(WIN32)
            target_compile_definitions(cyc_window_mods PRIVATE CYC_HOST_EXTRAS_STRONG=1)
        endif()
        target_compile_definitions(cyc_window_mods PRIVATE NESRECOMP_ENABLE_MODS=1 "CYC_MOD_GAME_ID=\"cyc-replay-test\""
            "CYC_MOD_ROM_CRC32=\"${replay_mod_crc}\"")
        if(MSVC)
            target_compile_definitions(cyc_window_mods PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        nesrecomp_cyc_enable_sdl(cyc_window_mods NO_DEV_UI)
        set(RECOMP_UI_ENABLE_MODS ON)
        nesrecomp_cyc_enable_recomp_ui(cyc_window_mods)
        unset(RECOMP_UI_ENABLE_MODS)
        nesrecomp_cyc_stage_replay_package(cyc_window_mods "cyc-replay-test" "${replay_mod_crc}")
        add_test(NAME cyc_replay_mods
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_replay.py
                    --window $<TARGET_FILE:cyc_window> --window-mods $<TARGET_FILE:cyc_window_mods>
                    --only mods --out ${CMAKE_CURRENT_BINARY_DIR}/replay_mods_test)
        set_tests_properties(cyc_replay_mods PROPERTIES TIMEOUT 900)
    endif()
    add_test(NAME cyc_cart_saves
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_cart_saves.py
                --exe $<TARGET_FILE:cyc_window> --out ${CMAKE_CURRENT_BINARY_DIR}/cart_saves)
    if(UNIX AND NOT APPLE)
        add_test(NAME cyc_cart_saves_appimage
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_cart_saves.py
                    --exe $<TARGET_FILE:cyc_window> --out ${CMAKE_CURRENT_BINARY_DIR}/cart_saves_appimage
                    --appimage)
    endif()
else()
    message(STATUS "SDL2 not found: cyc_input_test and cyc_window are not built")
endif()

# FDS media: the fixture generator runs first (FIXTURES_SETUP), then the test.
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
add_executable(cyc_fds_disk_test fds_disk_test.c)
if(MSVC)
    target_compile_definitions(cyc_fds_disk_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set(NESRECOMP_FDS_FIXTURES ${CMAKE_CURRENT_BINARY_DIR}/fds_fixtures)
add_test(NAME cyc_fds_fixtures
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/fds_fixtures.py
            --out ${NESRECOMP_FDS_FIXTURES})
set_tests_properties(cyc_fds_fixtures PROPERTIES FIXTURES_SETUP fds_fixtures)
add_test(NAME cyc_fds_disk_test COMMAND cyc_fds_disk_test ${NESRECOMP_FDS_FIXTURES})
set_tests_properties(cyc_fds_disk_test PROPERTIES FIXTURES_REQUIRED fds_fixtures)

# FDS RAM Adapter and drive: register/IRQ/drive contracts, then a synthetic
# BIOS (tools/cyc/fds_board_fixtures.py) run on the whole machine.
add_executable(cyc_fds_board_test fds_board_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_fds_board_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_fds_board_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_fds_board_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set(NESRECOMP_FDS_BOARD_FIXTURES ${CMAKE_CURRENT_BINARY_DIR}/fds_board_fixtures)
add_test(NAME cyc_fds_board_fixtures
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/fds_board_fixtures.py
            --out ${NESRECOMP_FDS_BOARD_FIXTURES})
set_tests_properties(cyc_fds_board_fixtures PROPERTIES FIXTURES_SETUP fds_board_fixtures)
add_test(NAME cyc_fds_board_test COMMAND cyc_fds_board_test ${NESRECOMP_FDS_BOARD_FIXTURES})
set_tests_properties(cyc_fds_board_test PROPERTIES FIXTURES_REQUIRED fds_board_fixtures)

# The presented width (cyc_video.h, common/nes_video_geometry.h): every mode's
# width, Fit's clamp, queuing after the window exists, the apply point, and a
# compositor's declared native origin (cyc_render.h).
add_executable(cyc_video_test video_test.c cyc_video.c cyc_render.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_video_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_video_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_video_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_video_test COMMAND cyc_video_test)
# QA pokes and holds (cyc_cheat.h) against a flat RAM stand-in.
add_executable(cyc_cheat_test cheat_test.c cyc_cheat.c)
target_include_directories(cyc_cheat_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
if(MSVC)
    target_compile_definitions(cyc_cheat_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_cheat_test COMMAND cyc_cheat_test)

# The light gun: connector bits, beam timing, sensor decay, offscreen aim,
# and save/snapshot restoration, including refusal of a damaged sensor state.
add_executable(cyc_zapper_test zapper_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_zapper_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_zapper_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_zapper_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_zapper_test COMMAND cyc_zapper_test)

# The console output stage (hw_apu.c, cyc_set_console): board defaults, each
# model's frequency and step response against its documented RC sections, and
# no effect on the machine. The FDS default uses the board fixtures' disk.
add_executable(cyc_console_audio_test console_audio_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES}
    cyc_native_none.c)
target_include_directories(cyc_console_audio_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_console_audio_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_console_audio_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_console_audio_test COMMAND cyc_console_audio_test ${NESRECOMP_FDS_BOARD_FIXTURES})
set_tests_properties(cyc_console_audio_test PROPERTIES FIXTURES_REQUIRED fds_board_fixtures)

# Compiled views of code in RAM (FDS disk files, captured code): a synthetic
# FDS program whose RAM code rewrites itself every way a view can go stale
# (tools/cyc/fds_ramview_fixtures.py), compiled from its disk, then again with
# the capture of a run; native, --interp-only and cyc_interp must match on
# every cycle at all four alignments. Needs the recompiler, built here.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../recompiler ${CMAKE_CURRENT_BINARY_DIR}/recompiler)

# Tests that compile a generated program build it with this build's toolchain,
# recorded here (tools/cyc/nested_build.py): cmake, generator, make program,
# compiler and tools, and for MSVC with a single-configuration generator the
# compiler environment this was configured in, so a plain ctest needs no
# developer prompt. The CTest commands only name this file.
function(nesrecomp_json_string out value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(${out} "\"${value}\"" PARENT_SCOPE)
endfunction()
set(NESRECOMP_NESTED_BUILD ${CMAKE_CURRENT_BINARY_DIR}/nested_build.json)
set(nested_fields "")
foreach(pair "cmake=${CMAKE_COMMAND}" "generator=${CMAKE_GENERATOR}" "platform=${CMAKE_GENERATOR_PLATFORM}"
             "toolset=${CMAKE_GENERATOR_TOOLSET}" "instance=${CMAKE_GENERATOR_INSTANCE}")
    string(FIND "${pair}" "=" eq)
    string(SUBSTRING "${pair}" 0 ${eq} key)
    math(EXPR eq "${eq} + 1")
    string(SUBSTRING "${pair}" ${eq} -1 value)
    nesrecomp_json_string(value "${value}")
    string(APPEND nested_fields "  \"${key}\": ${value},\n")
endforeach()
if(CMAKE_CONFIGURATION_TYPES)
    string(APPEND nested_fields "  \"multi_config\": true\n")
else()
    nesrecomp_json_string(make "${CMAKE_MAKE_PROGRAM}")
    nesrecomp_json_string(cc "${CMAKE_C_COMPILER}")
    string(APPEND nested_fields "  \"multi_config\": false,\n  \"make_program\": ${make},\n  \"c_compiler\": ${cc},\n")
    set(tools "")
    set(path_dirs "")
    foreach(pair "linker=${CMAKE_LINKER}" "rc=${CMAKE_RC_COMPILER}" "mt=${CMAKE_MT}" "ar=${CMAKE_AR}")
        string(FIND "${pair}" "=" eq)
        string(SUBSTRING "${pair}" 0 ${eq} key)
        math(EXPR eq "${eq} + 1")
        string(SUBSTRING "${pair}" ${eq} -1 value)
        if(value)
            nesrecomp_json_string(json "${value}")
            list(APPEND tools "\"${key}\": ${json}")
        endif()
    endforeach()
    list(JOIN tools ", " tools)
    string(APPEND nested_fields "  \"tools\": {${tools}},\n")
    set(env "")
    if(MSVC)
        foreach(tool "${CMAKE_C_COMPILER}" "${CMAKE_LINKER}" "${CMAKE_RC_COMPILER}" "${CMAKE_MT}")
            if(tool)
                get_filename_component(dir "${tool}" DIRECTORY)
                file(TO_NATIVE_PATH "${dir}" dir)
                nesrecomp_json_string(dir "${dir}")
                list(APPEND path_dirs "${dir}")
            endif()
        endforeach()
        list(REMOVE_DUPLICATES path_dirs)
        # Built as a string: the values are ;-separated and must not become CMake lists.
        foreach(var INCLUDE LIB LIBPATH)
            if(DEFINED ENV{${var}})
                nesrecomp_json_string(json "$ENV{${var}}")
                if(env)
                    string(APPEND env ", ")
                endif()
                string(APPEND env "\"${var}\": ${json}")
            endif()
        endforeach()
    endif()
    list(JOIN path_dirs ", " path_dirs)
    string(APPEND nested_fields "  \"env\": {${env}},\n  \"path\": [${path_dirs}]\n")
endif()
file(WRITE ${NESRECOMP_NESTED_BUILD} "{\n${nested_fields}}\n")
set(NESRECOMP_NESTED_BUILD_ARGS --toolchain ${NESRECOMP_NESTED_BUILD} --config "$<CONFIG>")

add_test(NAME cyc_rom_read_override
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_rom_read_override.py
        --recompiler $<TARGET_FILE:NESRecomp> --out ${CMAKE_CURRENT_BINARY_DIR}/rom-read-override
        ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_rom_read_override PROPERTIES TIMEOUT 300)

# Instructions that run past the end of a 4KB slot: compiled natively, under a
# run-time guard on the next slot's bank where the board does not wire it.
add_test(NAME cyc_crossslot_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_crossslot.py
        --recompiler $<TARGET_FILE:NESRecomp> --out ${CMAKE_CURRENT_BINARY_DIR}/crossslot
        ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_crossslot_test PROPERTIES TIMEOUT 600)

add_test(NAME cyc_data_mods
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_data_mods.py
        --recompiler $<TARGET_FILE:NESRecomp> --out ${CMAKE_CURRENT_BINARY_DIR}/data-mods
        ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_data_mods PROPERTIES TIMEOUT 300)

add_test(NAME cyc_ramview_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_ramviews.py
            --recompiler $<TARGET_FILE:NESRecomp> --interp $<TARGET_FILE:cyc_interp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/ramview_test ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_ramview_test PROPERTIES TIMEOUT 1800)

# The mod surface (tools/cyc/test_cyc_mods.py, a synthetic FDS program from
# tools/cyc/fds_mod_fixtures.py and the test plugin tests/mods/mod_test_extras.c):
# hook sites keyed on the code in RAM, native = interpreter, isolated calls
# that change nothing, committed calls, save states with mod records, and a
# plugin at an undeclared site refused.
add_test(NAME cyc_mods_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_mods.py
            --recompiler $<TARGET_FILE:NESRecomp> --out ${CMAKE_CURRENT_BINARY_DIR}/mods_test ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_mods_test PROPERTIES TIMEOUT 1800)

add_test(NAME cyc_extra_timing
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_extra_timing.py
            --host $<TARGET_FILE:cyc_interp> --out ${CMAKE_CURRENT_BINARY_DIR}/extra_timing_test)
set_tests_properties(cyc_extra_timing PROPERTIES TIMEOUT 300)

# FDS disk saves across processes: a synthetic program that saves to its disk
# (tools/cyc/fds_save_fixtures.py) run by cyc_interp at all four alignments:
# write -> save file -> reload round trips, the image never modified, foreign /
# corrupt / newer saves refused and left intact, save cadence, write protect,
# Mesen .ips export/import and the write position.
add_test(NAME cyc_fds_saves
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_fds_saves.py
            --host $<TARGET_FILE:cyc_interp> --out ${CMAKE_CURRENT_BINARY_DIR}/fds_saves)
set_tests_properties(cyc_fds_saves PROPERTIES TIMEOUT 900)
# The FDS sound unit (hw_fds_audio.c): synthetic FDS programs that exercise
# every register and behaviour the CPU can observe, compiled from their disks;
# native, --interp-only and cyc_interp must match on every cycle at all four
# alignments, every sound register read and every frame's sound state must
# match an independent model of Mesen's FdsAudio (tools/cyc/fds_audio_model.py),
# and the rendered PCM must have the expected pitch and FDS/2A03 level.
add_test(NAME cyc_fds_audio_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_fds_audio.py
            --recompiler $<TARGET_FILE:NESRecomp> --interp $<TARGET_FILE:cyc_interp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/fds_audio_test ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_fds_audio_test PROPERTIES TIMEOUT 1800)
# The FDS HLE tier (hw_fds_hle.c, common/nes_fds_hle.h) on the whole machine: a
# synthetic BIOS-and-game program whose disk-ID check anchor its identity file
# declares (tools/cyc/fds_hle_fixtures.py), with 2- and 4-sided disks, one per
# scenario (a program that asks the BIOS for side B, one that waits for the
# player, one that never asks, a drive poller, ambiguous / unmatched / multi-disk
# / already-inserted requests, a game that reads the header itself). Compiled
# with and without game.toml [fds] hle; auto swap on and off at all four
# alignments, native = --interp-only = cyc_interp, fast load hashing exactly as
# its absence, config precedence, refusals, a host disk change, --realtime.
add_test(NAME cyc_fds_hle_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_fds_hle.py
            --recompiler $<TARGET_FILE:NESRecomp> --interp $<TARGET_FILE:cyc_interp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/fds_hle_test ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_fds_hle_test PROPERTIES TIMEOUT 1800)
# The Disk action end to end on the standalone interpreter host
# (tools/cyc/test_cyc_disk_action.py, the synthetic program and 2- and 4-sided
# disks of fds_hle_fixtures.py): the swap reaches a program waiting for side B
# through the normal drive path (byte-identical to --fds-event), a peek or a
# timed-out press changes nothing, presses cycle every side of a two-disk
# image, and the toast shows in --present-out but never in the picture,
# --hash-out, --frame-log or the ring, at all four alignments.
add_test(NAME cyc_disk_action_run
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_disk_action.py
            --interp $<TARGET_FILE:cyc_interp> --out ${CMAKE_CURRENT_BINARY_DIR}/disk_action_run)
set_tests_properties(cyc_disk_action_run PROPERTIES TIMEOUT 900)
# The console output stage end to end (tools/cyc/test_cyc_console_audio.py):
# board defaults in cyc_interp, the nes and famicom renders pinned by SHA-256,
# their spectra against the models, and game.toml [game] console compiled in.
add_test(NAME cyc_console_audio_pcm
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_console_audio.py
            --recompiler $<TARGET_FILE:NESRecomp> --interp $<TARGET_FILE:cyc_interp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/console_audio_test ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_console_audio_pcm PROPERTIES TIMEOUT 1800)

# PAL master-clock ratio, frame/APU timing, opcode-only DMA and state phase.
add_executable(cyc_region_test region_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_region_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_region_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_region_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_region_test COMMAND cyc_region_test)

# Compile PPU/APU services twice; the rest of the exact machine is shared.
# General execution and per-cycle output remain independent reference paths.
# The dot-machine probes below exercise the per-dot PPU; the NATIVE service
# has none (its fallback is the HLE build's dot machine, covered there).
add_library(cyc_ppu_span_runtime OBJECT cpu6502.c cpu6502_interp.c hw_machine.c
    ${CYC_TEST_BOARD_SOURCES} hw_palette.c cyc_trace.c cyc_ring.c
    ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_ppu_span_runtime PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
if(NOT NESRECOMP_PPU_IMPL STREQUAL "FRAME" AND NOT NESRECOMP_PPU_IMPL STREQUAL "NATIVE")
foreach(kind candidate reference)
    add_executable(cyc_ppu_span_${kind} tests/ppu_span_probe.c hw_ppu.c hw_apu.c
        $<TARGET_OBJECTS:cyc_ppu_span_runtime>)
    target_include_directories(cyc_ppu_span_${kind} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_ppu_span_${kind} PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    if(MSVC)
        target_compile_definitions(cyc_ppu_span_${kind} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endforeach()
target_compile_definitions(cyc_ppu_span_reference PRIVATE NESRECOMP_PPU_LLE_REFERENCE=1 NESRECOMP_APU_LEVEL_REFERENCE=1)
target_compile_definitions(cyc_ppu_span_candidate PRIVATE NESRECOMP_APU_VERIFY_LEVELS=1)
add_test(NAME cyc_ppu_spans COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_ppu_spans.py
    --reference $<TARGET_FILE:cyc_ppu_span_reference>
    --candidate $<TARGET_FILE:cyc_ppu_span_candidate>)
set_tests_properties(cyc_ppu_spans PROPERTIES TIMEOUT 180)

# Compare the phase-specialized PAL scheduler against its universal tick loop,
# with the SAME PPU/APU implementation on both sides. The stimulus includes
# all PAL divider phases, split register cycles, DMA, IRQ/NMI and state replay.
add_library(cyc_pal_clock_runtime OBJECT cpu6502.c cpu6502_interp.c
    ${CYC_TEST_BOARD_SOURCES} hw_palette.c cyc_trace.c cyc_ring.c
    ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_pal_clock_runtime PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
foreach(kind candidate reference)
    add_executable(cyc_pal_clock_${kind} tests/ppu_span_probe.c hw_machine.c hw_ppu.c hw_apu.c
        $<TARGET_OBJECTS:cyc_pal_clock_runtime>)
    target_include_directories(cyc_pal_clock_${kind} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_pal_clock_${kind} PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    if(MSVC)
        target_compile_definitions(cyc_pal_clock_${kind} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endforeach()
target_compile_definitions(cyc_pal_clock_reference PRIVATE NESRECOMP_PAL_CLOCK_REFERENCE=1)
add_test(NAME cyc_pal_clock COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_ppu_spans.py
    --reference $<TARGET_FILE:cyc_pal_clock_reference>
    --candidate $<TARGET_FILE:cyc_pal_clock_candidate>)

endif()

add_executable(cyc_native_interval_probe tests/native_interval_probe.c hw_ppu.c hw_apu.c
    $<TARGET_OBJECTS:cyc_ppu_span_runtime>)
target_include_directories(cyc_native_interval_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_native_interval_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_native_interval_probe PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
# The same probe with every sprite-DMA cycle on the coupled clock.
add_library(cyc_oam_reference_runtime OBJECT cpu6502.c cpu6502_interp.c hw_machine.c
    ${CYC_TEST_BOARD_SOURCES} hw_palette.c cyc_trace.c cyc_ring.c
    ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_oam_reference_runtime PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_compile_definitions(cyc_oam_reference_runtime PRIVATE NESRECOMP_NATIVE_OAM_DMA=0)
add_executable(cyc_native_interval_oam_reference tests/native_interval_probe.c hw_ppu.c hw_apu.c
    $<TARGET_OBJECTS:cyc_oam_reference_runtime>)
target_include_directories(cyc_native_interval_oam_reference PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_native_interval_oam_reference PRIVATE ${NESRECOMP_CYC_LIBRARIES})
target_compile_definitions(cyc_native_interval_oam_reference PRIVATE NESRECOMP_NATIVE_OAM_DMA=0)
if(MSVC)
    target_compile_definitions(cyc_oam_reference_runtime PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(cyc_native_interval_oam_reference PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_native_intervals COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_native_intervals.py
    --probe $<TARGET_FILE:cyc_native_interval_probe>
    --oam-reference $<TARGET_FILE:cyc_native_interval_oam_reference>)
set_tests_properties(cyc_native_intervals PROPERTIES TIMEOUT 900)

add_executable(cyc_masked_irq_probe tests/masked_irq_probe.c hw_ppu.c hw_apu.c
    $<TARGET_OBJECTS:cyc_ppu_span_runtime>)
target_include_directories(cyc_masked_irq_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_masked_irq_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
add_test(NAME cyc_masked_irq COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_masked_irq.py
    --probe $<TARGET_FILE:cyc_masked_irq_probe>)

# The native picture service against the LLE dot machine on the same
# stimulus, whatever this tree is configured with: each executable fixes its
# own selection (the -U/-D options follow the directory's definitions on the
# command line). tests/native_picture_probe.c lists what is compared.
foreach(kind candidate reference)
    add_executable(cyc_native_picture_${kind} tests/native_picture_probe.c cpu6502.c cpu6502_interp.c
        hw_machine.c hw_ppu.c hw_apu.c ${CYC_TEST_BOARD_SOURCES} hw_palette.c cyc_trace.c cyc_ring.c
        ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
    target_include_directories(cyc_native_picture_${kind} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_native_picture_${kind} PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    target_compile_options(cyc_native_picture_${kind} PRIVATE
        -UNESRECOMP_PPU_HLE -UNESRECOMP_PPU_FRAME -UNESRECOMP_PPU_NATIVE)
    if(MSVC)
        target_compile_definitions(cyc_native_picture_${kind} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endforeach()
target_compile_options(cyc_native_picture_candidate PRIVATE -DNESRECOMP_PPU_HLE=1 -DNESRECOMP_PPU_NATIVE=1)
target_compile_options(cyc_native_picture_reference PRIVATE -DNESRECOMP_PPU_HLE=0 -DNESRECOMP_PPU_NATIVE=0)
add_test(NAME cyc_native_picture COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_native_picture.py
    --candidate $<TARGET_FILE:cyc_native_picture_candidate>
    --reference $<TARGET_FILE:cyc_native_picture_reference>)
set_tests_properties(cyc_native_picture PROPERTIES TIMEOUT 300)

if(NESRECOMP_PPU_IMPL STREQUAL "FRAME")
    add_executable(cyc_frame_ppu_state_test tests/frame_ppu_state_test.c hw_ppu.c hw_apu.c
        $<TARGET_OBJECTS:cyc_ppu_span_runtime>)
    target_include_directories(cyc_frame_ppu_state_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(cyc_frame_ppu_state_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    add_test(NAME cyc_frame_ppu_state COMMAND cyc_frame_ppu_state_test)
elseif(NOT NESRECOMP_PPU_IMPL STREQUAL "NATIVE")
add_executable(cyc_raster_interval_probe tests/raster_interval_probe.c hw_ppu.c hw_apu.c
    $<TARGET_OBJECTS:cyc_ppu_span_runtime>)
target_include_directories(cyc_raster_interval_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_raster_interval_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_raster_interval_probe PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_raster_intervals COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_raster_intervals.py
    --probe $<TARGET_FILE:cyc_raster_interval_probe>
    --out ${CMAKE_CURRENT_BINARY_DIR}/raster_interval_results)
set_tests_properties(cyc_raster_intervals PROPERTIES TIMEOUT 600)

endif()

add_executable(cyc_isolated_native_probe tests/isolated_native_probe.c cpu6502.c cpu6502_interp.c
    hw_machine.c ${CYC_TEST_BOARD_SOURCES} hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c
    ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_isolated_native_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_isolated_native_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
target_compile_definitions(cyc_isolated_native_probe PRIVATE NESRECOMP_ISOLATED_NATIVE=1 NESRECOMP_NATIVE_PRG_GUARDS=1)
if(MSVC)
    target_compile_definitions(cyc_isolated_native_probe PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_isolated_native COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_isolated_native.py
    --probe $<TARGET_FILE:cyc_isolated_native_probe>
    --out ${CMAKE_CURRENT_BINARY_DIR}/isolated_native_results)
set_tests_properties(cyc_isolated_native PROPERTIES TIMEOUT 600)
add_test(NAME cyc_apu_output_states COMMAND cyc_isolated_native_probe --audio-state)
set_tests_properties(cyc_apu_output_states PROPERTIES TIMEOUT 60)

get_target_property(ISOLATION_PROBE_SOURCES cyc_isolated_native_probe SOURCES)
add_executable(cyc_isolation_storage_reference_probe ${ISOLATION_PROBE_SOURCES})
target_include_directories(cyc_isolation_storage_reference_probe PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_isolation_storage_reference_probe PRIVATE ${NESRECOMP_CYC_LIBRARIES})
target_compile_definitions(cyc_isolation_storage_reference_probe PRIVATE NESRECOMP_ISOLATED_NATIVE=1
    NESRECOMP_NATIVE_PRG_GUARDS=1 NESRECOMP_ISOLATION_STORAGE_REFERENCE=1)
add_test(NAME cyc_isolation_storage COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_isolated_native.py
    --probe $<TARGET_FILE:cyc_isolated_native_probe>
    --storage-reference $<TARGET_FILE:cyc_isolation_storage_reference_probe>
    --out ${CMAKE_CURRENT_BINARY_DIR}/isolation_storage_results)
set_tests_properties(cyc_isolation_storage PROPERTIES TIMEOUT 600)

add_executable(cyc_content_test content_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_content_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_content_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_content_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_content_test COMMAND cyc_content_test)

add_executable(cyc_return_test return_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_return_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_return_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_return_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_return_test COMMAND cyc_return_test)

add_executable(cyc_ram_policy_test ram_policy_test.c cpu6502.c cpu6502_interp.c hw_machine.c ${CYC_TEST_BOARD_SOURCES}
    hw_ppu.c hw_apu.c hw_palette.c cyc_trace.c cyc_ring.c ${NESRECOMP_CYC_SCHEDULER_SOURCES} cyc_native_none.c)
target_include_directories(cyc_ram_policy_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(cyc_ram_policy_test PRIVATE ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(cyc_ram_policy_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME cyc_ram_policy_test COMMAND cyc_ram_policy_test)

# Low-level generated-ROM probes retain the independent reference provider.
set(NESRECOMP_PPU_REFERENCE_TEST_IMPL "${NESRECOMP_PPU_IMPL}")
if(NESRECOMP_PPU_IMPL STREQUAL "FRAME")
    set(NESRECOMP_PPU_REFERENCE_TEST_IMPL "LLE")
elseif(NESRECOMP_PPU_IMPL STREQUAL "NATIVE")
    set(NESRECOMP_PPU_REFERENCE_TEST_IMPL "HLE")
endif()

# Declared SNROM copies: byte-validated native SRAM, stable read gates, every
# alignment, public code writes/commits and current-build snapshot replay.
add_test(NAME cyc_cart_ramviews_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_cart_ramviews.py
            --recompiler $<TARGET_FILE:NESRecomp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/cart_ramviews_test
            --ppu ${NESRECOMP_PPU_REFERENCE_TEST_IMPL} ${NESRECOMP_NESTED_BUILD_ARGS})
set_tests_properties(cyc_cart_ramviews_test PROPERTIES TIMEOUT 900)

# Atomic-PRG admission: fresh metadata, changed instructions, folded
# external data, pointer escapes and cache generations, traced and untraced.
add_test(NAME cyc_prg_guards_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_prg_guards.py
            --recompiler $<TARGET_FILE:NESRecomp>
            --out ${CMAKE_CURRENT_BINARY_DIR}/prg_guards_test
            --ppu ${NESRECOMP_PPU_REFERENCE_TEST_IMPL} ${NESRECOMP_NESTED_BUILD_ARGS})

if(TARGET SDL2::SDL2)
    # Existing HD corpus, also consumed by the real resident renderer. Hosts
    # without a usable GL context skip this optional check; CPU tests still run.
    add_executable(cyc_hdpack_gpu_test tests/hdpack_plan_probe.c tests/hdpack_gpu_probe.c cyc_hd_gpu.c cyc_hd_gpu_cache.c)
    target_compile_definitions(cyc_hdpack_gpu_test PRIVATE CYC_WITH_SDL=1 NESRECOMP_HDPACK_GPU_PROBE=1 NESRECOMP_HDPACK_CACHE_PROBE=1)
    target_include_directories(cyc_hdpack_gpu_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include ${CMAKE_CURRENT_SOURCE_DIR}/../src ${CMAKE_CURRENT_SOURCE_DIR}/../external)
    target_link_libraries(cyc_hdpack_gpu_test PRIVATE SDL2::SDL2 ${NESRECOMP_CYC_LIBRARIES})
    add_test(NAME cyc_hdpack_gpu COMMAND cyc_hdpack_gpu_test)
    set_tests_properties(cyc_hdpack_gpu PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
endif()

if(TARGET SDL2::SDL2)
    add_executable(cyc_voxel_profile_test tests/voxel_profile_test.c)
    target_include_directories(cyc_voxel_profile_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    target_compile_definitions(cyc_voxel_profile_test PRIVATE NESRECOMP_CYCLE_PRESENTATION SDL_MAIN_HANDLED)
    target_link_libraries(cyc_voxel_profile_test PRIVATE SDL2::SDL2)
    if(MSVC)
        target_compile_options(cyc_voxel_profile_test PRIVATE /Gy /Gw)
        target_link_options(cyc_voxel_profile_test PRIVATE /OPT:REF)
    else()
        target_compile_options(cyc_voxel_profile_test PRIVATE -ffunction-sections -fdata-sections)
        if(APPLE)
            target_link_options(cyc_voxel_profile_test PRIVATE -Wl,-dead_strip)
        else()
            target_link_options(cyc_voxel_profile_test PRIVATE -Wl,--gc-sections)
        endif()
    endif()
    add_test(NAME cyc_voxel_profile_test COMMAND cyc_voxel_profile_test)
endif()

if(TARGET recomp_net AND TARGET SDL2::SDL2)
        set(overlay_sources ${NESRECOMP_CYC_SOURCES})
        list(FILTER overlay_sources EXCLUDE REGEX "cyc_host_extras_none\\.c$")
        add_executable(cyc_window_overlay ${overlay_sources} cyc_native_none.c tests/ui_overlay_extras.cpp)
        target_include_directories(cyc_window_overlay PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
        target_link_libraries(cyc_window_overlay PRIVATE ${NESRECOMP_CYC_LIBRARIES})
        target_compile_features(cyc_window_overlay PRIVATE cxx_std_17)
        nesrecomp_cyc_enable_sdl(cyc_window_overlay NO_DEV_UI)
        nesrecomp_cyc_enable_recomp_ui(cyc_window_overlay)
        add_test(NAME cyc_window_overlay COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cyc/test_cyc_overlay.py
            --window $<TARGET_FILE:cyc_window_overlay> --out ${CMAKE_CURRENT_BINARY_DIR}/overlay_run)
        set_tests_properties(cyc_window_overlay PROPERTIES TIMEOUT 120)
endif()

if(TARGET SDL2::SDL2)
    add_executable(cyc_chat_online_test tests/chat_online_test.c)
    target_compile_definitions(cyc_chat_online_test PRIVATE NESRECOMP_NET=1 SDL_MAIN_HANDLED)
    target_include_directories(cyc_chat_online_test PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/netplay ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    target_link_libraries(cyc_chat_online_test PRIVATE SDL2::SDL2 ${NESRECOMP_CYC_LIBRARIES})
    if(WIN32)
        target_link_libraries(cyc_chat_online_test PRIVATE ws2_32)
    endif()
    add_test(NAME cyc_chat_online COMMAND cyc_chat_online_test)
endif()
