# Opt-in cycle backend for existing game projects. See PROJECTS.md.
include_guard(GLOBAL)
# Generated code is never committed; refuse a source tree that tracks it.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/NesGeneratedCodePolicy.cmake")
nesrecomp_reject_tracked_generated_code("${CMAKE_CURRENT_SOURCE_DIR}")
# Startup logs and Windows crash dumps from the first statement of main: an
# engine default for every title (the release package then carries
# DIAGNOSTICS.md and Collect-Diagnostics.cmd, tools/package_cycle_windows.ps1).
option(NESRECOMP_STARTUP_DIAGNOSTICS "Record startup logs and Windows crash dumps before opening the launcher" ON)
set(NESRECOMP_GAME_VERSION "development" CACHE STRING "Game release version in diagnostic logs")
set(NESRECOMP_BUILD_REVISION "unknown" CACHE STRING "Source revision in diagnostic logs")
include("${CMAKE_CURRENT_LIST_DIR}/../recomp_net.cmake")
# Quick builds by default; release is a named choice (cmake/NesBuildProfile.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/NesBuildProfile.cmake")

# recomp-ui (launcher + in-game menu, runner/cyc/cyc_ui.h) for windowed
# targets. NESRECOMP_RECOMP_UI names a checkout; empty uses the calling
# project's recomp-ui/ submodule when it carries what the cycle host needs
# (the runtime toast, the ROM-picker override); OFF, or NESRECOMP_HEADLESS,
# builds without it. recomp_ui.cmake has to be included here, at file scope:
# it enables C++ for the directory.
set(NESRECOMP_RECOMP_UI "" CACHE STRING "recomp-ui checkout for the cycle host's launcher and menu (empty: <source>/recomp-ui if usable; OFF: none)")
set(NESRECOMP_CYC_RECOMP_UI_ROOT "")
function(_nesrecomp_recomp_ui_usable dir out why)
    set(${out} FALSE PARENT_SCOPE)
    if(NOT EXISTS "${dir}/recomp_ui.cmake" OR NOT EXISTS "${dir}/src/recomp_runtime_ui.h")
        set(${why} "no recomp_ui.cmake / src/recomp_runtime_ui.h" PARENT_SCOPE)
        return()
    endif()
    file(READ "${dir}/src/recomp_runtime_ui.h" rui)
    file(READ "${dir}/src/recomp_launcher.h" launcher)
    if(NOT rui MATCHES "RECOMP_RUNTIME_UI_HAS_TOAST" OR NOT launcher MATCHES "RECOMP_LAUNCHER_HAS_ROM_PATTERNS"
       OR NOT launcher MATCHES "settings_bindings")
        set(${why} "it predates the runtime toast / ROM-picker override (recomp-ui feat/fds-disk-ui)" PARENT_SCOPE)
        return()
    endif()
    set(${out} TRUE PARENT_SCOPE)
endfunction()
if(NOT NESRECOMP_HEADLESS AND NOT NESRECOMP_RECOMP_UI STREQUAL "OFF")
    if(NESRECOMP_RECOMP_UI)
        get_filename_component(_nes_rui "${NESRECOMP_RECOMP_UI}" ABSOLUTE)
        _nesrecomp_recomp_ui_usable("${_nes_rui}" _nes_rui_ok _nes_rui_why)
        if(NOT _nes_rui_ok)
            message(FATAL_ERROR "NESRECOMP_RECOMP_UI=${_nes_rui}: ${_nes_rui_why}")
        endif()
    elseif(EXISTS "${CMAKE_SOURCE_DIR}/recomp-ui/recomp_ui.cmake")
        set(_nes_rui "${CMAKE_SOURCE_DIR}/recomp-ui")
        _nesrecomp_recomp_ui_usable("${_nes_rui}" _nes_rui_ok _nes_rui_why)
        if(NOT _nes_rui_ok)
            message(WARNING "${_nes_rui}: ${_nes_rui_why}; the cycle host builds without the launcher and menu "
                            "(bump the submodule, or set NESRECOMP_RECOMP_UI)")
        endif()
    endif()
    if(_nes_rui_ok)
        set(RECOMP_UI_ROOT "${_nes_rui}" CACHE PATH "Root directory of the recomp-ui launcher repo" FORCE)
        include("${_nes_rui}/recomp_ui.cmake")
        set(NESRECOMP_CYC_RECOMP_UI_ROOT "${_nes_rui}")
        message(STATUS "cycle backend: recomp-ui launcher and menu from ${_nes_rui}")
    endif()
endif()
# Every windowed game has the mod runtime, which is C++ (nesrecomp_add_cycle_game).
if(NOT NESRECOMP_HEADLESS AND NOT CMAKE_CXX_COMPILER_LOADED)
    enable_language(CXX)
endif()

# No build-machine path in the program (cmake/NesBuildPaths.cmake): every
# directory the game compiles from has a fixed name in __FILE__ and debug info.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/NesBuildPaths.cmake")
get_filename_component(_nes_engine_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
nesrecomp_map_build_paths(
    "${CMAKE_SOURCE_DIR}" "."
    "${CMAKE_BINARY_DIR}" "build"
    "${_nes_engine_root}" "nesrecomp"
    "${NESRECOMP_CYC_RECOMP_UI_ROOT}" "recomp-ui"
    "${NESRECOMP_RECOMP_NET_ROOT}" "recomp-net"
    "${NESRECOMP_RBENGINE_ROOT}" "retcomm-rbengine"
    "${NESRECOMP_SHARED_CORE_ROOT}" "shared-cores")

function(nesrecomp_add_cycle_game target)
    cmake_parse_arguments(CYC "HEADLESS;NO_RECOMP_UI;MODS;HD_PACKS;TWITCH_CHAT;WIDESCREEN;INTERPOLATION" "ROM;GAME_CONFIG;SEED_FILE;CAPTURE_FILE;RECOMPILER;BIOS;BOXART;GAME_ID;PLAYERS;ZAPPER_PORT;REGION;PASSWORD_SAVE;PASSWORD_SAVE_LABEL;WIDESCREEN_OPTIONS;SLOWDOWN_LINES"
        "HOST_EXTRAS" ${ARGN})
    if(CYC_UNPARSED_ARGUMENTS OR NOT CYC_ROM)
        message(FATAL_ERROR "nesrecomp_add_cycle_game requires ROM; unknown arguments: ${CYC_UNPARSED_ARGUMENTS}")
    endif()
    nesrecomp_reject_tracked_generated_code("${CMAKE_CURRENT_SOURCE_DIR}")
    set(cyc_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    get_filename_component(root "${cyc_dir}/../.." ABSOLUTE)
    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    if(NOT CYC_RECOMPILER AND NESRECOMP_DISK_RECOMPILER)
        set(CYC_RECOMPILER "${NESRECOMP_DISK_RECOMPILER}")
    endif()
    if(NOT CYC_RECOMPILER)
        if(CMAKE_CROSSCOMPILING)
            message(FATAL_ERROR "Cross builds require RECOMPILER pointing to a runnable host NESRecomp")
        endif()
        # Code generation determines the source list, so bootstrap the small
        # host compiler during configure, in its own build directory.
        set(host_build "${CMAKE_BINARY_DIR}/nesrecomp-host")
        set(host_args -G "${CMAKE_GENERATOR}" -DCMAKE_BUILD_TYPE=Release
            "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}")
        if(CMAKE_GENERATOR_PLATFORM)
            list(APPEND host_args -A "${CMAKE_GENERATOR_PLATFORM}")
        endif()
        if(CMAKE_GENERATOR_TOOLSET)
            list(APPEND host_args -T "${CMAKE_GENERATOR_TOOLSET}")
        endif()
        if(CMAKE_GENERATOR_INSTANCE)
            list(APPEND host_args "-DCMAKE_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}")
        endif()
        # The same tools as this build, not whatever the PATH finds first.
        if(NOT CMAKE_CONFIGURATION_TYPES)
            foreach(var CMAKE_MAKE_PROGRAM CMAKE_LINKER CMAKE_RC_COMPILER CMAKE_MT CMAKE_AR)
                if(${var})
                    list(APPEND host_args "-D${var}=${${var}}")
                endif()
            endforeach()
        endif()
        file(MAKE_DIRECTORY "${host_build}")
        execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}/recompiler" -B "${host_build}" ${host_args}
            RESULT_VARIABLE result OUTPUT_FILE "${host_build}/configure.log" ERROR_FILE "${host_build}/configure.err")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Host compiler configure failed (${result}); see ${host_build}/configure.err")
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" --build "${host_build}" --config Release --parallel 2
            RESULT_VARIABLE result OUTPUT_FILE "${host_build}/build.log" ERROR_FILE "${host_build}/build.err")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Host compiler build failed (${result}); see ${host_build}/build.log and build.err")
        endif()
        set(CYC_RECOMPILER "${host_build}/NESRecomp${CMAKE_EXECUTABLE_SUFFIX}")
        if(CMAKE_CONFIGURATION_TYPES)
            set(CYC_RECOMPILER "${host_build}/Release/NESRecomp${CMAKE_EXECUTABLE_SUFFIX}")
        endif()
        file(GLOB_RECURSE host_inputs CONFIGURE_DEPENDS
            "${root}/recompiler/src/*.c" "${root}/recompiler/src/*.h" "${root}/common/*.h")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            ${host_inputs} "${root}/recompiler/CMakeLists.txt")
    endif()
    set(project_dir "${CMAKE_CURRENT_BINARY_DIR}/cycle-${target}")
    set(args --rom "${CYC_ROM}" --recompiler "${CYC_RECOMPILER}" --out "${project_dir}")
    if(CYC_GAME_CONFIG)
        list(APPEND args --game "${CYC_GAME_CONFIG}")
    endif()
    if(CYC_SEED_FILE)
        list(APPEND args --seeds "${CYC_SEED_FILE}")
    endif()
    if(CYC_CAPTURE_FILE)
        list(APPEND args --captures "${CYC_CAPTURE_FILE}")
    endif()
    if(CYC_BIOS)
        list(APPEND args --fds-bios "${CYC_BIOS}")
    endif()
    # Regional dumps declared with nesrecomp_add_cycle_image: every program is
    # compiled under its own prefix (multi-image build), this one as cycp0_.
    get_property(_nes_images GLOBAL PROPERTY NESRECOMP_CYC_IMAGES)
    if(_nes_images)
        list(APPEND args --program-prefix cycp0_)
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${root}/tools/cyc/prepare_project.py" ${args}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" RESULT_VARIABLE result
        OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Cycle code generation failed (${result}):\n${output}\n${error}")
    endif()
    include("${project_dir}/sources.cmake")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${CYC_PROJECT_DEPENDS} "${root}/tools/cyc/prepare_project.py")
    include("${cyc_dir}/cyc.cmake")
    set(_nes_program_sources ${CYC_PROJECT_SOURCES})
    set(_nes_mod_crcs "${CYC_PROJECT_MOD_CRC32}")
    if(_nes_images)
        _nesrecomp_cyc_add_images(${target} "${root}" "${CYC_RECOMPILER}" "${CYC_REGION}" "${_nes_images}"
            _nes_image_sources _nes_image_launcher _nes_image_crcs)
        list(APPEND _nes_program_sources ${_nes_image_sources})
        list(APPEND NESRECOMP_CYC_EXTRA_ROM_SHA256 ${_nes_image_launcher})
        list(APPEND _nes_mod_crcs ${_nes_image_crcs})
        set_property(GLOBAL PROPERTY NESRECOMP_CYC_IMAGES "")
    endif()
    add_executable(${target} ${NESRECOMP_CYC_SOURCES} ${_nes_program_sources})
    if(_nes_images)
        target_compile_definitions(${target} PRIVATE CYC_MULTI_PROGRAM=1)
    endif()
    if(NESRECOMP_DISK_SOURCES)
        target_compile_definitions(${target} PRIVATE NESRECOMP_HAS_FDS=1)
    endif()
    # Every board builds the interval executor in; each board states its
    # deadlines or declines at runtime (hw_cart_native_deadline/_decline).
    target_compile_definitions(${target} PRIVATE NESRECOMP_NATIVE_INTERVALS=${CYC_PROJECT_NATIVE_INTERVALS})
    if(NOT CYC_HOST_EXTRAS)
        target_compile_definitions(${target} PRIVATE CYC_HOST_EXTRAS_STRONG=1)
    endif()
    if(MSVC)
        # A clean Windows machine need not have the VC redistributable.
        # Stage the compiler's redistributable DLLs, never System32 copies.
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
        include(InstallRequiredSystemLibraries)
        foreach(runtime IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${runtime}" "$<TARGET_FILE_DIR:${target}>"
                VERBATIM)
        endforeach()
    elseif(WIN32 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        # A MinGW build links the GCC/libc++ runtime, the unwinder and the
        # threads shim dynamically: stage them from the compiler's own bin
        # directory beside the executable, or a machine without the toolchain
        # stops in the loader with 0xC0000135 (STATUS_DLL_NOT_FOUND).
        get_filename_component(_nes_cc_bin "${CMAKE_C_COMPILER}" DIRECTORY)
        set(_nes_mingw_dlls "")
        foreach(pattern "libgcc_s_*.dll" "libstdc++-*.dll" "libwinpthread-*.dll" "libc++.dll" "libunwind.dll")
            file(GLOB _nes_found "${_nes_cc_bin}/${pattern}")
            list(APPEND _nes_mingw_dlls ${_nes_found})
        endforeach()
        foreach(runtime IN LISTS _nes_mingw_dlls)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${runtime}" "$<TARGET_FILE_DIR:${target}>"
                VERBATIM)
        endforeach()
        if(NOT _nes_mingw_dlls)
            message(WARNING "${target}: no MinGW runtime DLLs beside ${CMAKE_C_COMPILER}; "
                            "the program will need the toolchain on PATH to start")
        endif()
    endif()
    set_property(TARGET ${target} PROPERTY NESRECOMP_CYCLE_BACKEND TRUE)
    if(NESRECOMP_CYC_EXTRA_ROM_SHA256)
        target_compile_definitions(${target} PRIVATE CYC_MULTI_IMAGE=1)
    endif()
    target_compile_features(${target} PRIVATE c_std_11)
    target_include_directories(${target} PRIVATE ${NESRECOMP_CYC_INCLUDE_DIRS})
    target_link_libraries(${target} PRIVATE ${NESRECOMP_CYC_LIBRARIES})
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(${target} PRIVATE "CYC_BUILD_VERSION=\"${NESRECOMP_GAME_VERSION}\"")
    target_compile_definitions(${target} PRIVATE "CYC_BUILD_REVISION=\"${NESRECOMP_BUILD_REVISION}\"")
    if(NESRECOMP_STARTUP_DIAGNOSTICS)
        target_compile_definitions(${target} PRIVATE CYC_STARTUP_DIAGNOSTICS=1)
        if(MSVC)
            # Preserve optimized release code and matching symbols for reports.
            target_compile_options(${target} PRIVATE /Zi)
            target_link_options(${target} PRIVATE /DEBUG /OPT:REF /OPT:ICF)
        endif()
    endif()
    if(MSVC)
        # Sources are UTF-8; MSVC on a CJK code page (932/936/949) misreads them otherwise.
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
    if(CYC_PASSWORD_SAVE)
        target_compile_definitions(${target} PRIVATE "CYC_GAME_PASSWORD_SAVE=\"${CYC_PASSWORD_SAVE}\"")
        if(CYC_PASSWORD_SAVE_LABEL)
            target_compile_definitions(${target} PRIVATE "CYC_GAME_PASSWORD_SAVE_LABEL=\"${CYC_PASSWORD_SAVE_LABEL}\"")
        endif()
    endif()
    if(CYC_PLAYERS)
        if(NOT CYC_PLAYERS MATCHES "^[1234]$")
            message(FATAL_ERROR "PLAYERS must be 1, 2, 3 or 4 (logical input seats; two physical NES ports)")
        endif()
        target_compile_definitions(${target} PRIVATE CYC_GAME_PLAYERS=${CYC_PLAYERS})
        target_compile_definitions(${target} PRIVATE NESRECOMP_GAME_PLAYERS=${CYC_PLAYERS})
        if(CYC_PLAYERS GREATER 2)
            target_compile_definitions(${target} PRIVATE CYC_INPUT_PLAYERS=${CYC_PLAYERS})
            target_compile_definitions(${target} PRIVATE NESRECOMP_INPUT_SEATS=${CYC_PLAYERS})
        endif()
    endif()
    if(CYC_HOST_EXTRAS)
        # See cyc_host_extras.h for the game's optional host additions.
        # the game's additions (cyc_host_extras.h): its window, options,
        # per-frame work, compositor (cyc_render.h) and mods
        target_sources(${target} PRIVATE ${CYC_HOST_EXTRAS})
        set_property(TARGET ${target} PROPERTY NESRECOMP_CYC_HOST_EXTRAS TRUE)
    endif()
    if(CYC_REGION)
        if(CYC_REGION STREQUAL "NTSC")
            target_compile_definitions(${target} PRIVATE CYC_GAME_REGION=0)
        elseif(CYC_REGION STREQUAL "PAL")
            target_compile_definitions(${target} PRIVATE CYC_GAME_REGION=1)
        else()
            message(FATAL_ERROR "REGION must be NTSC or PAL")
        endif()
    endif()
    # Accessories are decided at build time: the game's own code first, then the
    # engine's cartridge database (tools/cyc/known_devices.tsv, from the pinned
    # MesenNesDB.txt), and an explicit keyword overrides both.
    #  - Zapper: reading the light-gun bits of $4017 (D3 light, D4 trigger) is
    #    not proof of a Zapper (the Power Pad, Arkanoid's Vaus and the Family
    #    Trainer read the same bits), so the code is not used; the database's
    #    NES 2.0 input device 8 (Zapper on $4017) puts it on port 2.
    #  - Players: 1 or 2 standard controllers cannot be told apart from the code
    #    or the database, and the four-player adapters (devices 2 and 3) have no
    #    emulation in the engine; PLAYERS decides, else the engine's 2.
    set(_nes_accessories "")
    set(_nes_db_device "${CYC_PROJECT_INPUT_DEVICE}")
    if(CYC_ZAPPER_PORT)
        if(NOT CYC_ZAPPER_PORT MATCHES "^[12]$")
            message(FATAL_ERROR "ZAPPER_PORT must be 1 or 2")
        endif()
        set(_nes_zapper "${CYC_ZAPPER_PORT}")
        set(_nes_zapper_from "ZAPPER_PORT")
    elseif(_nes_db_device STREQUAL "8")
        set(_nes_zapper 2)
        set(_nes_zapper_from "cartridge database (input device 8, Zapper on $4017)")
    else()
        set(_nes_zapper "")
        set(_nes_zapper_from "none (cartridge database input device: ${_nes_db_device})")
        if(NOT _nes_db_device)
            set(_nes_zapper_from "none (standard controllers or not in the cartridge database)")
        elseif(_nes_db_device MATCHES "^(7|9)$")
            # A Vs. System Zapper or two Zappers: one Zapper port is all the host has.
            message(WARNING "${target}: the cartridge database names input device ${_nes_db_device} "
                            "(Vs. Zapper / two Zappers), which the engine cannot attach; pass ZAPPER_PORT to choose a port")
        endif()
    endif()
    if(_nes_zapper)
        target_compile_definitions(${target} PRIVATE CYC_GAME_ZAPPER_PORT=${_nes_zapper})
    endif()
    set(_nes_players "${CYC_PLAYERS}")
    if(CYC_PLAYERS)
        set(_nes_players_from "PLAYERS")
    else()
        set(_nes_players 2)
        set(_nes_players_from "engine default (not detectable; PLAYERS overrides)")
    endif()
    set_property(TARGET ${target} PROPERTY NESRECOMP_ZAPPER_PORT "${_nes_zapper}")
    string(CONCAT _nes_accessories
        "# Accessories decided at configure time (runner/cyc/project.cmake)\n"
        "zapper_port=${_nes_zapper}\nzapper_source=${_nes_zapper_from}\n"
        "players=${_nes_players}\nplayers_source=${_nes_players_from}\n"
        "database_input_device=${_nes_db_device}\n")
    file(WRITE "${project_dir}/accessories.txt" "${_nes_accessories}")
    if(_nes_zapper)
        message(STATUS "${target}: Zapper on port ${_nes_zapper} from ${_nes_zapper_from}")
    else()
        message(STATUS "${target}: no Zapper: ${_nes_zapper_from}")
    endif()
    # The mod package runtime (runner/include/mod_runtime.h, docs/MOD_PACKAGES.md)
    # is in every windowed game: the launcher's Mods screen, the runtime menu's
    # rows, the engine's own packages (Replay capture) and whatever the player
    # installs. Packages target the game id and the image's identity (CRC32 of
    # the cartridge payload after its iNES header, or of the disk's side data).
    # MODS is still accepted; it is what gives a headless (test) target mods.
    set(_nes_mods FALSE)
    if(CYC_MODS OR (NOT CYC_HEADLESS AND NOT NESRECOMP_HEADLESS))
        set(_nes_mods TRUE)
    endif()
    set(_nes_game_id_from "GAME_ID")
    if(_nes_mods AND NOT CYC_GAME_ID)
        # No GAME_ID: game.toml [game] output_prefix, else the target's name.
        if(CYC_PROJECT_GAME_ID)
            set(CYC_GAME_ID "${CYC_PROJECT_GAME_ID}")
            set(_nes_game_id_from "game.toml output_prefix")
        else()
            string(TOLOWER "${target}" CYC_GAME_ID)
            string(REGEX REPLACE "[^a-z0-9]+" "-" CYC_GAME_ID "${CYC_GAME_ID}")
            string(REGEX REPLACE "^-|-$" "" CYC_GAME_ID "${CYC_GAME_ID}")
            set(_nes_game_id_from "target name")
        endif()
    endif()
    if(_nes_mods)
        if(NOT CMAKE_CXX_COMPILER_LOADED)
            message(FATAL_ERROR "nesrecomp_add_cycle_game(${target}): the mod runtime is C++; declare CXX in project()")
        endif()
        target_sources(${target} PRIVATE "${root}/runner/src/mod_runtime.cpp" "${root}/runner/src/crc32.c")
        target_include_directories(${target} PRIVATE "${root}/runner/include")
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE NESRECOMP_ENABLE_MODS=1 "CYC_MOD_GAME_ID=\"${CYC_GAME_ID}\""
            "CYC_MOD_ROM_CRC32=\"${CYC_PROJECT_MOD_CRC32}\"")
        set(RECOMP_UI_ENABLE_MODS ON)
        # "Replay capture" (default on) for every title with mods: cyc_replay.h.
        nesrecomp_cyc_stage_replay_package(${target} "${CYC_GAME_ID}" "${_nes_mod_crcs}")
    endif()
    # The engine's Widescreen mod (cyc_widescreen.h): the title has widescreen
    # and registers its projection hook; the engine owns the package.
    if(CYC_WIDESCREEN AND _nes_mods)
        set(_nes_ws_options "")
        if(CYC_WIDESCREEN_OPTIONS)
            get_filename_component(_nes_ws_options "${CYC_WIDESCREEN_OPTIONS}" ABSOLUTE)
        endif()
        target_compile_definitions(${target} PRIVATE CYC_ENGINE_WIDESCREEN=1)
        nesrecomp_cyc_stage_widescreen_package(${target} "${CYC_GAME_ID}" "${_nes_mod_crcs}" "${_nes_ws_options}")
    elseif(CYC_WIDESCREEN_OPTIONS)
        message(FATAL_ERROR "WIDESCREEN_OPTIONS needs WIDESCREEN")
    endif()
    if(DEFINED CYC_SLOWDOWN_LINES)
        if(NOT _nes_mods OR NOT CYC_SLOWDOWN_LINES MATCHES "^[1-9][0-9]?[0-9]?$" OR CYC_SLOWDOWN_LINES GREATER 262)
            message(FATAL_ERROR "SLOWDOWN_LINES requires mods and an integer from 1 to 262")
        endif()
        target_compile_definitions(${target} PRIVATE CYC_SLOWDOWN_LINES=${CYC_SLOWDOWN_LINES})
        nesrecomp_cyc_stage_feature_package(${target} "${CYC_GAME_ID}" "${_nes_mod_crcs}" slowdown)
    endif()
    if(CYC_INTERPOLATION AND _nes_mods)
        target_compile_definitions(${target} PRIVATE CYC_ENGINE_INTERPOLATION=1)
        nesrecomp_cyc_stage_interpolation_package(${target} "${CYC_GAME_ID}" "${_nes_mod_crcs}")
    endif()
    if(CYC_HD_PACKS)
        if(NOT _nes_mods)
            message(FATAL_ERROR "HD_PACKS needs the mod runtime (a windowed target, or MODS)")
        endif()
        include("${cyc_dir}/hdpack.cmake")
        nesrecomp_cyc_enable_hdpack(${target} MODS)
    endif()
    set(_nes_linked_ui_root "")
    if(NOT CYC_HEADLESS)
        nesrecomp_cyc_enable_sdl(${target})
        get_target_property(_chat_sdl ${target} NESRECOMP_CYC_SDL)
        if(CYC_TWITCH_CHAT AND _nes_mods AND _chat_sdl)
            nesrecomp_cyc_stage_chat_package(${target} "${CYC_GAME_ID}" "${_nes_mod_crcs}")
        endif()
        if(NESRECOMP_CYC_RECOMP_UI_ROOT AND NOT CYC_NO_RECOMP_UI)
            set(boxart "")
            if(CYC_BOXART)
                set(boxart BOXART "${CYC_BOXART}")
            endif()
            # Multi-image builds (cyc_game_image_accepted) also accept their
            # extra images in the launcher, so the picker is not a stricter gate
            # than the host. NESRECOMP_CYC_EXTRA_ROM_SHA256 holds their digests
            # in the launcher's hashing convention; cyc_ui_launcher.c reads a
            # comma separated list.
            set(_nesrecomp_launcher_sha256 "${CYC_PROJECT_LAUNCHER_SHA256}")
            foreach(_nesrecomp_extra IN LISTS NESRECOMP_CYC_EXTRA_ROM_SHA256)
                if(_nesrecomp_extra)
                    string(APPEND _nesrecomp_launcher_sha256 ",${_nesrecomp_extra}")
                endif()
            endforeach()
            nesrecomp_cyc_enable_recomp_ui(${target} ${boxart} ROM_SHA256 "${_nesrecomp_launcher_sha256}")
            if(_chat_sdl)
                set(_nes_linked_ui_root "${NESRECOMP_CYC_RECOMP_UI_ROOT}")
            endif()
            if(EXISTS "${NESRECOMP_CYC_RECOMP_UI_ROOT}/src/common/launcher_icons.h")
                target_compile_definitions(${target} PRIVATE CYC_LAUNCHER_SHORTCUTS=1)
            endif()
        endif()
    elseif(CYC_HOST_EXTRAS)
        message(STATUS "${target}: headless; HOST_EXTRAS only matter to the window")
    endif()
    # The build machine's image/BIOS paths (cyc.cmake NESRECOMP_BUILD_INPUT_PATHS):
    # a headless program may default to them; a windowed one never carries them.
    get_target_property(_nes_windowed ${target} NESRECOMP_CYC_SDL)
    if(NESRECOMP_BUILD_INPUT_PATHS STREQUAL "AUTO")
        if(_nes_windowed)
            set(_nes_input_paths 0)
        else()
            set(_nes_input_paths 1)
        endif()
    elseif(NESRECOMP_BUILD_INPUT_PATHS)
        set(_nes_input_paths 1)
    else()
        set(_nes_input_paths 0)
    endif()
    target_compile_definitions(${target} PRIVATE NESRECOMP_BUILD_INPUT_PATHS=${_nes_input_paths})
    # Development-only debug facilities share one AUTO policy (cyc.cmake).
    _nesrecomp_cyc_debug_setting(${target} NESRECOMP_DEBUG_RINGS)
    if(NOT _nes_windowed)
        _nesrecomp_cyc_debug_setting(${target} NESRECOMP_DEBUG_TCP)
    endif()
    set_property(TARGET ${target} PROPERTY NESRECOMP_ROM "${CYC_PROJECT_ROM}")
    message(STATUS "${target}: cycle backend, ROM SHA256 ${CYC_PROJECT_ROM_SHA256}")
    if(_nes_mods)
        message(STATUS "${target}: mods for ${CYC_GAME_ID} (from ${_nes_game_id_from}), image identity ${CYC_PROJECT_MOD_CRC32}")
    endif()
    # Capture source identity and effective flags only after a completed link;
    # reconfiguring an older binary must not relabel it for -SkipBuild.
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${Python3_EXECUTABLE}" "${root}/tools/build_record.py" capture
            --build "${CMAKE_BINARY_DIR}" --project "${CMAKE_CURRENT_SOURCE_DIR}"
            --engine "${root}" --target "${target}" --configuration "$<CONFIG>"
            --launcher "${_nes_linked_ui_root}"
        VERBATIM)
endfunction()

# Shared host components a title opts into by name, so no title lists engine
# source paths in HOST_EXTRAS:
#   nesrecomp_add_cycle_components(<target> <component>...)
#   presentation        cyc_presentation.c: the cycle machine's RAM and input
#                       for host-side presentation code
#   voxel               the voxel renderer, its screen profile and camera keys
#                       (adds presentation, which it needs)
#   foreign_controller  foreign_controller.c: a non-NES player character driven
#                       through the game's own movement
#   mod_audio           mod_audio.c: sound clips and streams mixed by mods
#   chr_override        override_chr.c + chr_codec.c: CHR dumps and PNG tile
#                       overrides a title's content tools load
function(nesrecomp_add_cycle_components target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "nesrecomp_add_cycle_components: '${target}' is not a target")
    endif()
    set(cyc_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    get_filename_component(root "${cyc_dir}/../.." ABSOLUTE)
    foreach(component IN LISTS ARGN)
        if(component STREQUAL "presentation")
            target_sources(${target} PRIVATE "${cyc_dir}/cyc_presentation.c")
        elseif(component STREQUAL "voxel")
            target_sources(${target} PRIVATE "${cyc_dir}/cyc_presentation.c"
                "${root}/runner/src/voxel_renderer.c" "${root}/runner/src/voxel_screen_profile.c"
                "${root}/runner/src/keybinds.c")
        elseif(component STREQUAL "foreign_controller")
            target_sources(${target} PRIVATE "${root}/runner/src/foreign_controller.c")
        elseif(component STREQUAL "mod_audio")
            target_sources(${target} PRIVATE "${root}/runner/src/mod_audio.c")
        elseif(component STREQUAL "chr_override")
            target_sources(${target} PRIVATE "${root}/runner/src/override_chr.c" "${root}/runner/src/chr_codec.c")
            target_include_directories(${target} PRIVATE "${root}/runner/src")
        else()
            message(FATAL_ERROR "nesrecomp_add_cycle_components: unknown component '${component}' "
                                "(presentation, voxel, foreign_controller, mod_audio, chr_override)")
        endif()
    endforeach()
    target_include_directories(${target} PRIVATE "${root}/runner/include")
endfunction()

# Regional dumps of one game in one executable (PAL and NTSC, revisions):
#   nesrecomp_add_cycle_image(NAME <name> ROM <image> [GAME_CONFIG <toml>]
#       [SEED_FILE <file>] [CAPTURE_FILE <file>] [REGION NTSC|PAL])
# before nesrecomp_add_cycle_game, whose ROM is the primary image. Every image
# gets its own compiled program; the player picks the ROM in the launcher, the
# host runs the program compiled from it (cyc_native_program_select) with that
# image's region, and mods target every image's identity. An image whose ROM
# is not supplied is left out: a build carries the dumps it was given.
# OVERLAY: a cartridge that exists only while the game runs, made from the
# player's ROM by an HD pack's own patch (NESModHdPack patched_image). It is
# compiled the same way, but is no ROM to choose and no identity mods name.
function(nesrecomp_add_cycle_image)
    cmake_parse_arguments(IMG "OVERLAY" "NAME;ROM;GAME_CONFIG;SEED_FILE;CAPTURE_FILE;REGION" "" ${ARGN})
    if(IMG_UNPARSED_ARGUMENTS OR NOT IMG_NAME MATCHES "^[a-z0-9_]+$")
        message(FATAL_ERROR "nesrecomp_add_cycle_image: NAME (a-z, 0-9, _) is required; unknown arguments: ${IMG_UNPARSED_ARGUMENTS}")
    endif()
    if(IMG_REGION AND NOT IMG_REGION MATCHES "^(NTSC|PAL)$")
        message(FATAL_ERROR "nesrecomp_add_cycle_image(${IMG_NAME}): REGION must be NTSC or PAL")
    endif()
    if(NOT IMG_ROM OR NOT EXISTS "${IMG_ROM}")
        message(STATUS "image ${IMG_NAME}: not supplied (${IMG_ROM}); this build leaves it out")
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY NESRECOMP_CYC_IMAGES "${IMG_NAME}")
    foreach(key ROM GAME_CONFIG SEED_FILE CAPTURE_FILE REGION OVERLAY)
        set(value "${IMG_${key}}")
        if(value AND NOT key MATCHES "^(REGION|OVERLAY)$")
            get_filename_component(value "${value}" ABSOLUTE)
        endif()
        set_property(GLOBAL PROPERTY NESRECOMP_CYC_IMAGE_${IMG_NAME}_${key} "${value}")
    endforeach()
endfunction()

function(_nesrecomp_cyc_region_value region out)
    if(region STREQUAL "NTSC")
        set(${out} 0 PARENT_SCOPE)
    elseif(region STREQUAL "PAL")
        set(${out} 1 PARENT_SCOPE)
    else()
        set(${out} -1 PARENT_SCOPE)
    endif()
endfunction()

# One image's program (its own scope: sources.cmake sets the CYC_PROJECT_* names).
function(_nesrecomp_cyc_prepare_image target root recompiler name index out_sources out_launcher out_crc)
    foreach(key ROM GAME_CONFIG SEED_FILE CAPTURE_FILE)
        get_property(${key} GLOBAL PROPERTY NESRECOMP_CYC_IMAGE_${name}_${key})
    endforeach()
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/cycle-${target}-${name}")
    set(args --rom "${ROM}" --recompiler "${recompiler}" --out "${dir}" --program-prefix cycp${index}_)
    if(GAME_CONFIG)
        list(APPEND args --game "${GAME_CONFIG}")
    endif()
    if(SEED_FILE)
        list(APPEND args --seeds "${SEED_FILE}")
    endif()
    if(CAPTURE_FILE)
        list(APPEND args --captures "${CAPTURE_FILE}")
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${root}/tools/cyc/prepare_project.py" ${args}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" RESULT_VARIABLE result
        OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Cycle code generation for image ${name} failed (${result}):\n${output}\n${error}")
    endif()
    include("${dir}/sources.cmake")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CYC_PROJECT_DEPENDS})
    message(STATUS "${target}: image ${name}, ROM SHA256 ${CYC_PROJECT_ROM_SHA256}, image identity ${CYC_PROJECT_MOD_CRC32}")
    set(${out_sources} ${CYC_PROJECT_SOURCES} PARENT_SCOPE)
    set(${out_launcher} "${CYC_PROJECT_LAUNCHER_SHA256}" PARENT_SCOPE)
    set(${out_crc} "${CYC_PROJECT_MOD_CRC32}" PARENT_SCOPE)
endfunction()

# Every declared image's program plus the table the host selects from
# (cyc_recomp.h CycNativeProgram); the primary image is program 0.
function(_nesrecomp_cyc_add_images target root recompiler primary_region images out_sources out_launcher out_crcs)
    set(sources "")
    set(launcher "")
    set(crcs "")
    set(entries "")
    set(table "")
    _nesrecomp_cyc_region_value("${primary_region}" region)
    set(programs "primary|${region}")
    set(index 1)
    foreach(name IN LISTS images)
        _nesrecomp_cyc_prepare_image(${target} "${root}" "${recompiler}" ${name} ${index} image_sources image_launcher image_crc)
        list(APPEND sources ${image_sources})
        get_property(image_overlay GLOBAL PROPERTY NESRECOMP_CYC_IMAGE_${name}_OVERLAY)
        if(NOT image_overlay)
            list(APPEND launcher "${image_launcher}")
            list(APPEND crcs "${image_crc}")
        endif()
        get_property(image_region GLOBAL PROPERTY NESRECOMP_CYC_IMAGE_${name}_REGION)
        _nesrecomp_cyc_region_value("${image_region}" region)
        list(APPEND programs "${name}|${region}")
        math(EXPR index "${index} + 1")
    endforeach()
    set(index 0)
    foreach(program IN LISTS programs)
        string(REPLACE "|" ";" fields "${program}")
        list(GET fields 0 name)
        list(GET fields 1 region)
        set(p "cycp${index}_")
        string(APPEND entries "
extern const char *${p}native_program_name, *${p}native_display_name;
extern const uint32_t ${p}native_prg_hash, ${p}native_cart_hash, ${p}native_fds_bios_crc32;
extern const uint16_t ${p}native_observed_reads[];
extern const unsigned ${p}native_observed_read_count;
extern const char *${p}native_fds_bios_path, *${p}native_fds_image_path, *${p}native_fds_hle;
extern const uint8_t ${p}native_console;
bool ${p}native_has(uint16_t addr);
bool ${p}native_prg_guard_available(void);
bool ${p}native_prg_code_byte(uint32_t offset);
void ${p}native_run(void);
extern const CycRamView *const ${p}native_ram_views[];
extern const uint32_t ${p}native_ram_view_count;
extern const CycHookSite ${p}native_hook_sites[];
extern const uint32_t ${p}native_hook_site_count;
static const CycNativeProgram program${index} = {
    \"${name}\", ${region}, &${p}native_program_name, &${p}native_display_name,
    &${p}native_prg_hash, &${p}native_cart_hash, &${p}native_fds_bios_crc32,
    ${p}native_observed_reads, &${p}native_observed_read_count,
    &${p}native_fds_bios_path, &${p}native_fds_image_path, &${p}native_fds_hle, &${p}native_console,
    ${p}native_has, GUARD(${p}native_prg_guard_available), ${p}native_prg_code_byte, ${p}native_run,
    ${p}native_ram_views, &${p}native_ram_view_count, ${p}native_hook_sites, &${p}native_hook_site_count,
};
")
        string(APPEND table "&program${index}, ")
        math(EXPR index "${index} + 1")
    endforeach()
    set(file "${CMAKE_CURRENT_BINARY_DIR}/cycle-${target}-programs.c")
    set(content "/* Generated by runner/cyc/project.cmake: the programs of a multi-image build. */
#include <stdbool.h>
#include <stdint.h>
#include \"cyc_recomp.h\"
#if NESRECOMP_NATIVE_PRG_GUARDS
#define GUARD(fn) fn
#else
#define GUARD(fn) 0
#endif
${entries}
const CycNativeProgram *const cyc_native_programs[] = { ${table}};
const unsigned cyc_native_program_count = ${index}u;
const CycNativeProgram *cyc_native_program = &program0;
bool cyc_native_program_select(uint32_t prg_hash) {
    for (unsigned i = 0; i < cyc_native_program_count; ++i)
        if (*cyc_native_programs[i]->prg_hash == prg_hash) {
            cyc_native_program = cyc_native_programs[i];
            return true;
        }
    return false;
}
")
    set(old "")
    if(EXISTS "${file}")
        file(READ "${file}" old)
    endif()
    if(NOT old STREQUAL content)
        file(WRITE "${file}" "${content}")
    endif()
    message(STATUS "${target}: multi-image build, programs (name|region): ${programs}")
    set(${out_sources} "${file}" ${sources} PARENT_SCOPE)
    set(${out_launcher} ${launcher} PARENT_SCOPE)
    set(${out_crcs} ${crcs} PARENT_SCOPE)
endfunction()
