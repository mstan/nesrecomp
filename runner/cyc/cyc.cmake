# runner/cyc/cyc.cmake - sources for NESRecomp --cycle-accurate game projects.
#
#   set(NESRECOMP_ROOT <path to nesrecomp>)
#   include(${NESRECOMP_ROOT}/runner/cyc/cyc.cmake)
#   add_executable(MyGame ${NESRECOMP_CYC_SOURCES} generated/<prefix>_cyc.c)
#   target_include_directories(MyGame PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
#   target_link_libraries(MyGame PRIVATE ${NESRECOMP_CYC_LIBRARIES})
#   nesrecomp_cyc_enable_sdl(MyGame)      # optional window and audio (runner/external/SDL2)
#   nesrecomp_cyc_enable_recomp_ui(MyGame) # optional launcher + in-game menu (after
#                                         # include(<recomp-ui>/recomp_ui.cmake) at file scope)
#   nesrecomp_cyc_add_oracle(cyc_oracle)  # optional TriCNES reference executable (needs CXX)
#
# NESRECOMP_DEV_UI (default OFF) builds the window's developer surface: the
# FDS drive bar and the dev keys (F1-F4, F6+ HLE toggles, coverage in the
# title). Production builds have neither; their HLE options are in the menu.
#
# The runtime is C11. The replay archive, oracle and recomp-ui glue use C++.

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/NesSharedRuntime.cmake")

set(NESRECOMP_CYC_DIR ${CMAKE_CURRENT_LIST_DIR})
include("${NESRECOMP_CYC_DIR}/../recomp_net.cmake")

# The engine path, an engine property (a title never sets it):
#   hle (default) the native path: the native picture service (NESRECOMP_PPU_IMPL
#                 NATIVE), the native APU operation and native wait operations;
#   lle           the one named reference build: the LLE PPU dot machine, the
#                 per-cycle APU executor and every wait iteration executed as
#                 instructions. Use its own build tree; it is never packaged
#                 (tools/package_cycle_windows.ps1).
# The three switches below stay individually settable for engine work in an
# hle tree; lle sets all three to their reference values.
set(NESRECOMP_ENGINE_PATH "hle" CACHE STRING "hle: native path (default); lle: the reference build")
set_property(CACHE NESRECOMP_ENGINE_PATH PROPERTY STRINGS hle lle)
if(NESRECOMP_ENGINE_PATH STREQUAL "lle")
    set(NESRECOMP_PPU_IMPL "LLE" CACHE STRING "Cycle PPU implementation" FORCE)
    set(NESRECOMP_APU_OPERATION OFF CACHE BOOL "Native timestamped APU operation" FORCE)
    set(NESRECOMP_NATIVE_WAIT_LOOPS OFF CACHE BOOL "Native CPU wait operations" FORCE)
elseif(NOT NESRECOMP_ENGINE_PATH STREQUAL "hle")
    message(FATAL_ERROR "NESRECOMP_ENGINE_PATH must be hle or lle (got '${NESRECOMP_ENGINE_PATH}')")
endif()
message(STATUS "nesrecomp: engine path ${NESRECOMP_ENGINE_PATH}")
include(${NESRECOMP_CYC_DIR}/ppu_implementation.cmake)

# The native timestamped APU operation is the default for every title and
# platform; it engages at power-on wherever its runtime eligibility holds
# (hw_apu.c apu_power_on) and counts why it declines (HR_apu_operation).
# OFF is the deliberate reference build: the per-cycle APU executor only.
option(NESRECOMP_APU_OPERATION "Native timestamped APU operation (OFF: per-cycle reference APU)" ON)
# Native wait operations are the default for every title. The recompiler
# recognizes wait loops by shape (JMP-self, LDA-zp/BPL|BEQ-back,
# TAY/LDA-zp/BNE/JMP-back; cyc_codegen.c emit_instruction) and the runtime
# admits each entry by the loop's exit condition and the machine state,
# counting every declined candidate by reason (HR_wait). OFF is the
# reference build that executes every wait iteration as instructions.
option(NESRECOMP_NATIVE_WAIT_LOOPS "Native CPU wait operations (OFF: execute wait loops as instructions)" ON)
if(NESRECOMP_NATIVE_WAIT_LOOPS)
    add_compile_definitions(NESRECOMP_NATIVE_WAIT_LOOPS=1)
endif()
if(NESRECOMP_APU_OPERATION)
    # Only these two translation units own the producer and its clock cursor.
    # Keep unrelated generated code/UI/libraries identical in matched builds.
    set_property(SOURCE "${NESRECOMP_CYC_DIR}/hw_apu.c" "${NESRECOMP_CYC_DIR}/hw_machine.c"
        APPEND PROPERTY COMPILE_DEFINITIONS NESRECOMP_APU_OPERATION=1)
endif()

# The path report (cyc_path_report.h) names where each build-fixed provider
# selection came from: the engine default (read from the file that declares
# it) or a build option that differs from it (a title's CMakeLists or the
# command line). Only cyc_path_report.c sees these definitions.
function(_nesrecomp_path_source key file regex value)
    file(STRINGS "${file}" _line REGEX "${regex}")
    string(REGEX MATCH "${regex}" _match "${_line}")
    set(_default "${CMAKE_MATCH_1}")
    set(_is_default 0)
    if(_default MATCHES "^(ON|OFF)$")
        if((value AND _default) OR (NOT value AND NOT _default))
            set(_is_default 1)
        endif()
    elseif("${value}" STREQUAL "${_default}")
        set(_is_default 1)
    endif()
    # Plain tokens only: a definition with spaces or ';' does not survive
    # every generator's command line. cyc_path_report.c spells the text.
    set_property(SOURCE "${NESRECOMP_CYC_DIR}/cyc_path_report.c" APPEND PROPERTY
        COMPILE_DEFINITIONS NESRECOMP_PATH_${key}_IS_DEFAULT=${_is_default} NESRECOMP_PATH_${key}_DEFAULT=${_default})
endfunction()
_nesrecomp_path_source(PPU "${NESRECOMP_CYC_DIR}/ppu_implementation.cmake"
    "set[(]NESRECOMP_PPU_IMPL \"([A-Z]+)\" CACHE" "${NESRECOMP_PPU_IMPL}")
_nesrecomp_path_source(APU "${CMAKE_CURRENT_LIST_FILE}"
    "^option[(]NESRECOMP_APU_OPERATION \"[^\"]*\" (ON|OFF)[)]" "${NESRECOMP_APU_OPERATION}")
_nesrecomp_path_source(WAIT "${CMAKE_CURRENT_LIST_FILE}"
    "^option[(]NESRECOMP_NATIVE_WAIT_LOOPS \"[^\"]*\" (ON|OFF)[)]" "${NESRECOMP_NATIVE_WAIT_LOOPS}")

# Link-time optimization across the runtime sources and the game's generated
# code: the cycle machine's per-CPU-cycle interface (hw_cycle_start,
# hw_cycle_finish, hw_read, ppu_dot, ...) is cross-TU calls from generated
# blocks and from cpu6502.h's inline helpers, and LTO lets the linker inline
# them. Opt a target in with nesrecomp_cyc_enable_lto(); MSVC is left alone,
# and NESRECOMP_CYC_NO_LTO opts out entirely.
function(nesrecomp_cyc_enable_lto target)
    if(NOT MSVC AND NOT NESRECOMP_CYC_NO_LTO)
        set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endfunction()

set(NESRECOMP_CYC_SOURCES
    ${NESRECOMP_DISK_SOURCES}
    ${NESRECOMP_CYC_DIR}/cpu6502.c
    ${NESRECOMP_CYC_DIR}/cpu6502_interp.c
    ${NESRECOMP_CYC_DIR}/hw_machine.c
    ${NESRECOMP_CYC_DIR}/hw_mapper.c
    ${NESRECOMP_CYC_DIR}/vendor/emu2413/emu2413.c
    ${NESRECOMP_CYC_DIR}/hw_ppu.c
    ${NESRECOMP_CYC_DIR}/hw_apu.c
    ${NESRECOMP_CYC_DIR}/hw_palette.c
    ${NESRECOMP_CYC_DIR}/cyc_trace.c
    ${NESRECOMP_CYC_DIR}/cyc_ring.c
    ${NESRECOMP_CYC_DIR}/cyc_run.c
    ${NESRECOMP_CYC_DIR}/cyc_ramview.c
    ${NESRECOMP_CYC_DIR}/cyc_host.c
    ${NESRECOMP_CYC_DIR}/cyc_diagnostics.c
    ${NESRECOMP_CYC_DIR}/cyc_path_report.c
    ${NESRECOMP_CYC_DIR}/cyc_accuracycoin.c
    ${NESRECOMP_CYC_DIR}/cyc_overlay.c
    # Game additions (cyc_host_extras.h, cyc_session.h), mod hook sites
    # (cyc_hooks.h), the machine as mods see it (cyc_mod.h), save states
    # (cyc_state.h) and the presented picture (cyc_video.h, cyc_render.h).
    ${NESRECOMP_CYC_DIR}/cyc_host_extras_none.c
    ${NESRECOMP_CYC_DIR}/cyc_session.c
    ${NESRECOMP_CYC_DIR}/cyc_hooks.c
    ${NESRECOMP_CYC_DIR}/cyc_mod.c
    ${NESRECOMP_CYC_DIR}/cyc_cheat.c
    ${NESRECOMP_CYC_DIR}/cyc_replay.c
    ${NESRECOMP_CYC_DIR}/cyc_state.c
    ${NESRECOMP_CYC_DIR}/cyc_video.c
    ${NESRECOMP_CYC_DIR}/cyc_render.c
    ${NESRECOMP_CYC_DIR}/cyc_widescreen.c
    ${NESRECOMP_CYC_DIR}/cyc_interpolation.c
    # The trusted-plugin registries (runner/include/mod_function_hooks.h,
    # mod_savestate.h): dependency-free C, linked whether or not a game has mods.
    ${NESRECOMP_CYC_DIR}/../src/mod_function_hooks.c
    ${NESRECOMP_CYC_DIR}/../src/mod_savestate.c
    ${NESRECOMP_CYC_DIR}/../src/rollback/nes_session_config.c
)
if(NOT NESRECOMP_DISK_SOURCES)
    set(NESRECOMP_DISK_BIOS_SOURCE "${NESRECOMP_CYC_DIR}/cyc_disk_none.c")
    list(APPEND NESRECOMP_CYC_SOURCES ${NESRECOMP_CYC_DIR}/cyc_disk_none.c)
endif()
set(NESRECOMP_CYC_INCLUDE_DIRS ${NESRECOMP_CYC_DIR} ${NESRECOMP_CYC_DIR}/../include ${NESRECOMP_DISK_INCLUDE_DIRS})
# The scheduler and what it runs besides the machine (hook sites, isolated
# mod calls and the snapshot they are undone with), for tests that link the
# machine without a host. cyc_host_extras_host_free.c answers the hook sites'
# host-extras query there (never listed with NESRECOMP_CYC_SOURCES).
set(NESRECOMP_CYC_SCHEDULER_SOURCES
    ${NESRECOMP_CYC_DIR}/cyc_run.c
    ${NESRECOMP_CYC_DIR}/cyc_ramview.c
    ${NESRECOMP_CYC_DIR}/cyc_hooks.c
    ${NESRECOMP_CYC_DIR}/cyc_host_extras_host_free.c
    ${NESRECOMP_CYC_DIR}/cyc_mod.c
    ${NESRECOMP_CYC_DIR}/cyc_state.c
    ${NESRECOMP_CYC_DIR}/../src/mod_function_hooks.c
    ${NESRECOMP_CYC_DIR}/../src/mod_savestate.c
)
option(NESRECOMP_DEV_UI "Window developer surface: FDS drive bar, dev keys (F1-F4, F6+), coverage title" OFF)
# A headless (development) program keeps the build machine's disk image and
# BIOS paths as its defaults. A windowed program never does: the player picks
# the image in the launcher, so it carries no path of the machine that built
# it. AUTO follows the target; ON or OFF forces it for every target.
set(NESRECOMP_BUILD_INPUT_PATHS "AUTO" CACHE STRING
    "Compile the build machine's input paths in as defaults (AUTO: headless targets only)")
set_property(CACHE NESRECOMP_BUILD_INPUT_PATHS PROPERTY STRINGS AUTO ON OFF)
# The debug rings (the machine's event ring, cyc_ring.h, and the foreign
# movement controllers' trace ring, foreign_controller.h) are a debug tool:
# development builds record them, the player program does not. AUTO (default) decides per target in
# nesrecomp_add_cycle_game: on for a headless target, a target with the
# developer surface (NESRECOMP_DEV_UI or DEV_UI), the LLE reference build and
# the Debug configuration; off for the windowed player program. ON or OFF
# forces it for every target (the packager refuses a windowed ON build).
set(NESRECOMP_DEBUG_RINGS "AUTO" CACHE STRING
    "Debug rings (cyc_ring.h, foreign_controller.h): AUTO (development builds only), ON or OFF")
set_property(CACHE NESRECOMP_DEBUG_RINGS PROPERTY STRINGS AUTO ON OFF)
if(NOT NESRECOMP_DEBUG_RINGS MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "NESRECOMP_DEBUG_RINGS must be AUTO, ON or OFF (got '${NESRECOMP_DEBUG_RINGS}')")
endif()
# The loopback debug server follows the same development-only policy. In a
# player build it has no transport, commands or activation path.
set(NESRECOMP_DEBUG_TCP "AUTO" CACHE STRING
    "TCP debug server: AUTO (development builds only), ON or OFF")
set_property(CACHE NESRECOMP_DEBUG_TCP PROPERTY STRINGS AUTO ON OFF)
if(NOT NESRECOMP_DEBUG_TCP MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "NESRECOMP_DEBUG_TCP must be AUTO, ON or OFF (got '${NESRECOMP_DEBUG_TCP}')")
endif()

# Keep the debug facilities' AUTO policy identical, including multi-config
# builds. The resolved target property is also available to packaging tools.
function(_nesrecomp_cyc_debug_setting target setting)
    get_target_property(_windowed ${target} NESRECOMP_CYC_SDL)
    get_target_property(_dev_ui ${target} NESRECOMP_CYC_DEV_UI)
    if("${${setting}}" STREQUAL "ON")
        set(_enabled 1)
    elseif("${${setting}}" STREQUAL "OFF")
        set(_enabled 0)
    elseif(NOT _windowed OR _dev_ui OR NESRECOMP_ENGINE_PATH STREQUAL "lle")
        set(_enabled 1)
    else()
        set(_enabled "$<IF:$<CONFIG:Debug>,1,0>")
    endif()
    target_compile_definitions(${target} PRIVATE "${setting}=${_enabled}")
    set_property(TARGET ${target} PROPERTY ${setting} "${_enabled}")
endfunction()
set(NESRECOMP_SHADER_PRESET_DIR "" CACHE PATH "Shared GLSL presets to stage under assets/shaders")
set(NESRECOMP_CYC_LIBRARIES "")
if(UNIX)
    # The C runtime's NTSC palette uses sin/cos. C++ oracle linking can hide
    # this dependency, but plain C executables need libm explicitly on Linux.
    list(APPEND NESRECOMP_CYC_LIBRARIES m)
endif()

# The TriCNES oracle: TriCNES's complete machine with the same host, writing
# the same --hash-out/--trace-out files as a recompiled build. Used only to
# check NESRecomp's implementation; it needs no generated code.
function(nesrecomp_cyc_add_oracle target)
    add_executable(${target}
        ${NESRECOMP_CYC_DIR}/tric_core.cpp
        ${NESRECOMP_CYC_DIR}/cyc_trace.c
        ${NESRECOMP_CYC_DIR}/cyc_host.c
        ${NESRECOMP_CYC_DIR}/cyc_accuracycoin.c
    )
    target_compile_definitions(${target} PRIVATE CYC_ORACLE)
    target_include_directories(${target} PRIVATE ${NESRECOMP_CYC_DIR})
    if(MSVC)
        # The ported core keeps C#'s implicit narrowing conversions.
        target_compile_options(${target} PRIVATE /W3 /wd4244 /wd4267 /wd4305 /wd4838 /wd4309 /bigobj)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        # The same implicit narrowings are errors under clang's -Wc++11-narrowing.
        target_compile_options(${target} PRIVATE -Wno-c++11-narrowing -Wno-narrowing)
    endif()
endfunction()

# Exhaustive check of the CPU operation helpers in cpu6502.h. Build it with
# the game's compiler and flags.
set(NESRECOMP_CYC_HELPER_TEST_SOURCES ${NESRECOMP_CYC_DIR}/cyc_helper_test.c)

# Adds the SDL2 window and audio (cyc_sdl.c), its input actions and bindings
# (cyc_input.c), settings (cyc_settings.c, config.ini) and development-only
# TCP debug server (cyc_tcp.c, NESRECOMP_DEBUG_TCP) to
# a host executable if SDL2 is found. Without it the executable
# is headless only. DEV_UI / NO_DEV_UI override NESRECOMP_DEV_UI for this target. A game's own
# host extras (cyc_host_extras.h) replace the default cyc_host_extras_none.c
# provides (it is in NESRECOMP_CYC_SOURCES and gives way to a definition).
function(nesrecomp_cyc_enable_sdl target)
    cmake_parse_arguments(SDLOPT "DEV_UI;NO_DEV_UI" "" "" ${ARGN})
    get_filename_component(_nes_sdl_vc "${NESRECOMP_CYC_DIR}/../external/SDL2/cmake" REALPATH)
    if(WIN32)
        list(APPEND CMAKE_PREFIX_PATH "${_nes_sdl_vc}")
    elseif(SDL2_DIR)
        # Older native Linux/macOS configurations cached this VC-only SDK.
        # Discard just that selection; keep explicit platform SDKs intact.
        get_filename_component(_nes_sdl_cached "${SDL2_DIR}" REALPATH)
        if("${_nes_sdl_cached}" STREQUAL "${_nes_sdl_vc}")
            unset(SDL2_DIR CACHE)
            unset(SDL2_DIR)
        endif()
    endif()
    find_package(SDL2 CONFIG QUIET)
    if(NOT SDL2_FOUND)
        message(STATUS "${target}: SDL2 not found, building headless only")
        return()
    endif()
    target_sources(${target} PRIVATE ${NESRECOMP_CYC_DIR}/cyc_sdl.c ${NESRECOMP_CYC_DIR}/cyc_input.c
        ${NESRECOMP_CYC_DIR}/cyc_settings.c
        ${NESRECOMP_CYC_DIR}/cyc_chat.c ${NESRECOMP_CYC_DIR}/cyc_affinity.c
        ${NESRECOMP_CYC_DIR}/cyc_shader.c
        "${NESRECOMP_SHARED_CORE_ROOT}/recomp-presentation-core/src/sdl2.c")
    target_compile_definitions(${target} PRIVATE CYC_WITH_GLSL)
    target_compile_definitions(${target} PRIVATE CYC_WITH_SDL)
    # Reuse the persistence provider's zlib. Keep its Z_PREFIX and include
    # directory local to this writer, away from the game and other libraries.
    if(NOT TARGET nes_replay_archive)
        add_library(nes_replay_archive STATIC ${NESRECOMP_CYC_DIR}/cyc_replay_archive.cpp)
        target_compile_features(nes_replay_archive PRIVATE cxx_std_17)
        if(TARGET recomp_persistence_zlib)
            target_link_libraries(nes_replay_archive PRIVATE recomp_persistence_zlib)
        else()
            find_package(ZLIB 1.2.9 REQUIRED)
            target_link_libraries(nes_replay_archive PRIVATE ZLIB::ZLIB)
        endif()
    endif()
    target_link_libraries(${target} PRIVATE nes_replay_archive)
    # The pinned diagnostics provider rejects review in a player build.
    if(TARGET recomp-diagnostics-core::review)
        target_link_libraries(${target} PRIVATE recomp-diagnostics-core::review)
        set_property(SOURCE "${NESRECOMP_CYC_DIR}/cyc_sdl.c" APPEND PROPERTY
                     COMPILE_DEFINITIONS NESRECOMP_PANEL_REVIEW=1)
    endif()
    if((NESRECOMP_DEV_UI OR SDLOPT_DEV_UI) AND NOT SDLOPT_NO_DEV_UI)
        target_compile_definitions(${target} PRIVATE CYC_DEV_UI)
        set_property(TARGET ${target} PROPERTY NESRECOMP_CYC_DEV_UI TRUE)
    endif()
    set_property(TARGET ${target} PROPERTY NESRECOMP_CYC_SDL TRUE)
    _nesrecomp_cyc_debug_setting(${target} NESRECOMP_DEBUG_TCP)
    get_target_property(_nes_tcp ${target} NESRECOMP_DEBUG_TCP)
    target_sources(${target} PRIVATE "$<$<BOOL:${_nes_tcp}>:${NESRECOMP_CYC_DIR}/cyc_tcp.c>")
    if(WIN32)
        target_link_libraries(${target} PRIVATE "$<$<BOOL:${_nes_tcp}>:ws2_32>")
    endif()
    target_link_libraries(${target} PRIVATE SDL2::SDL2)
    if(NESRECOMP_SHADER_PRESET_DIR AND NOT (ANDROID OR EMSCRIPTEN))
        if(NOT IS_DIRECTORY "${NESRECOMP_SHADER_PRESET_DIR}")
            message(FATAL_ERROR "NESRECOMP_SHADER_PRESET_DIR does not name a preset directory")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${NESRECOMP_SHADER_PRESET_DIR}"
                "$<TARGET_FILE_DIR:${target}>/assets/shaders"
            VERBATIM)
    endif()
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:${target}>)
    endif()
endfunction()

# recomp-ui on a windowed host (cyc_ui.h): the pre-boot launcher and the
# in-game runtime menu. Needs nesrecomp_cyc_enable_sdl() first (it is skipped
# for a headless target) and recomp-ui's recomp_ui.cmake included at file
# scope (it enables C++ there; project.cmake does both for game projects).
#   BOXART file.tga       the launcher's box art
#   ROM_SHA256 hex        the image the launcher verifies (as it hashes: after
#                         an iNES header; a disk image whole)
function(nesrecomp_cyc_enable_recomp_ui target)
    cmake_parse_arguments(RUI "" "BOXART;ROM_SHA256" "" ${ARGN})
    get_target_property(sdl ${target} NESRECOMP_CYC_SDL)
    if(NOT sdl)
        return()
    endif()
    if(NOT COMMAND recomp_target_launcher_ui)
        message(FATAL_ERROR "nesrecomp_cyc_enable_recomp_ui(${target}): include recomp_ui.cmake first")
    endif()
    set(boxart "")
    if(RUI_BOXART)
        set(boxart BOXART "${RUI_BOXART}")
    endif()
    recomp_target_launcher_ui(${target} CONSOLE nes ${boxart})
    recomp_target_runtime_ui_sdlrenderer2(${target})
    target_sources(${target} PRIVATE ${NESRECOMP_CYC_DIR}/cyc_ui_menu.c ${NESRECOMP_CYC_DIR}/cyc_ui_launcher.c
        ${NESRECOMP_CYC_DIR}/cyc_ui_imgui.cpp ${NESRECOMP_CYC_DIR}/cyc_state_ui.cpp)
    _nesrecomp_add_recomp_net()
    _nesrecomp_add_rbengine()
    target_link_libraries(${target} PRIVATE recomp_net retcomm_rbengine)
    target_compile_definitions(${target} PRIVATE CYC_WITH_RECOMP_UI)
    if(RUI_ROM_SHA256)
        target_compile_definitions(${target} PRIVATE "CYC_LAUNCHER_ROM_SHA256=\"${RUI_ROM_SHA256}\"")
    endif()
endfunction()

# Titles can supply a plain TOML author name for generated packages.
if(NOT DEFINED NESRECOMP_MOD_AUTHOR)
    set(NESRECOMP_MOD_AUTHOR "NESRecomp")
elseif(NESRECOMP_MOD_AUTHOR STREQUAL "" OR NESRECOMP_MOD_AUTHOR MATCHES "[\"\\\\\r\n]|[$]<")
    message(FATAL_ERROR "NESRECOMP_MOD_AUTHOR must be a plain author name")
endif()

# The framework's replay-capture package (cyc_replay.h): the Mods feature "Replay
# capture" (group Developer), ON by default - the one deliberate exception to
# docs/MOD_PACKAGES.md "built-in features default to disabled". It targets one
# game id and image identity, so it is generated next to the executable at
# build-system generation time instead of being kept in every game; the trusted
# plugin it names ("nesrecomp.replay-capture") is in the shared cyc_replay.c.
# Called by nesrecomp_add_cycle_game for every title with the mod runtime.
function(nesrecomp_cyc_stage_replay_package target game_id rom_crc32)
    # One [[target]] per image the build carries (multi-image builds list several).
    set(targets "")
    foreach(crc IN LISTS rom_crc32)
        string(TOLOWER "${crc}" crc)
        string(APPEND targets "[[target]]\ngame_id = \"${game_id}\"\nrom_crc32 = \"${crc}\"\n\n")
    endforeach()
    file(GENERATE
        OUTPUT "$<TARGET_FILE_DIR:${target}>/mods/packages/nesrecomp.developer.replay/1.0.0/manifest.toml"
        CONTENT "format_version = 1
id = \"nesrecomp.developer.replay\"
version = \"1.0.0\"
name = \"Replay Capture\"
author = \"${NESRECOMP_MOD_AUTHOR}\"
description = \"Keeps a rolling recording of your play so a bug can be reproduced exactly. Files stay on your computer.\"
license = \"MIT\"
resolver = \"declarative\"
save_compatibility = \"stock\"

${targets}[[feature]]
id = \"replay-capture\"
name = \"Replay capture\"
description = \"Records up to an hour of offline play. Quit normally and share the newest replay ZIP in the diagnostics folder. Includes inputs, checkpoints, settings and logs, which may contain save data and local paths. Turn off to stop recording.\"
group = \"Developer\"
default_enabled = true

[[plugin]]
feature = \"replay-capture\"
id = \"nesrecomp.replay-capture\"
")
endfunction()

function(nesrecomp_cyc_stage_interpolation_package target game_id rom_crc32)
    nesrecomp_cyc_stage_feature_package(${target} "${game_id}" "${rom_crc32}" interpolation)
endfunction()

function(nesrecomp_cyc_stage_feature_package target game_id rom_crc32 feature)
    set(targets "")
    foreach(crc IN LISTS rom_crc32)
        string(TOLOWER "${crc}" crc)
        string(APPEND targets "[[target]]\ngame_id = \"${game_id}\"\nrom_crc32 = \"${crc}\"\n\n")
    endforeach()
    file(READ "${NESRECOMP_CYC_DIR}/${feature}_manifest.toml.in" manifest)
    string(REPLACE "@MOD_AUTHOR@" "${NESRECOMP_MOD_AUTHOR}" manifest "${manifest}")
    string(REPLACE "@TARGETS@" "${targets}" manifest "${manifest}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NESRECOMP_CYC_DIR}/${feature}_manifest.toml.in")
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:${target}>/mods/packages/nesrecomp.${feature}/1.0.0/manifest.toml" CONTENT "${manifest}")
endfunction()

# The engine's Widescreen mod accepts additional [[option]] blocks for
# feature "widescreen" from the title's options file.
function(nesrecomp_cyc_stage_widescreen_package target game_id rom_crc32 options_file)
    # One [[target]] per image the build carries (multi-image builds list several).
    set(targets "")
    foreach(crc IN LISTS rom_crc32)
        string(TOLOWER "${crc}" crc)
        string(APPEND targets "[[target]]\ngame_id = \"${game_id}\"\nrom_crc32 = \"${crc}\"\n\n")
    endforeach()
    set(extra "")
    if(options_file)
        file(READ "${options_file}" extra)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${options_file}")
    endif()
    file(GENERATE
        OUTPUT "$<TARGET_FILE_DIR:${target}>/mods/packages/nesrecomp.widescreen/1.0.0/manifest.toml"
        CONTENT "format_version = 1
id = \"nesrecomp.widescreen\"
version = \"1.0.0\"
name = \"Widescreen\"
author = \"${NESRECOMP_MOD_AUTHOR}\"
description = \"Shows more of the game to the sides. Turn it off for the original 4:3 picture.\"
license = \"MIT\"
resolver = \"declarative\"
save_compatibility = \"stock\"

${targets}[[feature]]
id = \"widescreen\"
name = \"Widescreen\"
description = \"Shows more of the game to the sides. Off is the original 4:3 picture.\"
group = \"Display\"
exclusive_group = \"display-mode\"
default_enabled = true

[[plugin]]
feature = \"widescreen\"
id = \"nesrecomp.widescreen\"

[[option]]
feature = \"widescreen\"
id = \"aspect\"
label = \"Aspect\"
type = \"choice\"
default = \"fit\"
[[option.choice]]
value = \"fit\"
label = \"Fit to screen\"
[[option.choice]]
value = \"16-9\"
label = \"16:9\"
[[option.choice]]
value = \"21-9\"
label = \"21:9\"
[[option.choice]]
value = \"32-9\"
label = \"32:9\"
${extra}")
endfunction()

# Opt-in: only a title that passes TWITCH_CHAT stages this content-free,
# default-off package. Without it the chat overlay never appears on the Mods page
# and cannot be activated.
function(nesrecomp_cyc_stage_chat_package target game_id rom_crc32)
    # One [[target]] per image the build carries (multi-image builds list several).
    set(targets "")
    foreach(crc IN LISTS rom_crc32)
        string(TOLOWER "${crc}" crc)
        string(APPEND targets "[[target]]\ngame_id = \"${game_id}\"\nrom_crc32 = \"${crc}\"\n\n")
    endforeach()
    file(GENERATE
        OUTPUT "$<TARGET_FILE_DIR:${target}>/mods/packages/nesrecomp.twitch-chat/1.0.0/manifest.toml"
        CONTENT "format_version = 1
id = \"nesrecomp.twitch-chat\"
version = \"1.0.0\"
name = \"Twitch Chat\"
author = \"${NESRECOMP_MOD_AUTHOR}\"
description = \"Optional Twitch chat overlay and chat-driven game effects.\"
license = \"MIT\"
resolver = \"declarative\"
save_compatibility = \"stock\"

${targets}[[feature]]
id = \"chat\"
name = \"Twitch chat and effects\"
description = \"Allows the separately started Twitch bridge to display chat and apply effects. Turning off clears messages and pending effects immediately. Game effects are blocked during online play.\"
group = \"Streaming\"
default_enabled = false

[[plugin]]
feature = \"chat\"
id = \"nesrecomp.twitch-chat\"
")
endfunction()
