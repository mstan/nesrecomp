# Shared host services; NES hardware, serializers and policies remain local.
include_guard(GLOBAL)
set(NESRECOMP_SHARED_CORE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../external/shared-cores" CACHE PATH
    "Pinned shared runtime provider source root")
set(_nes_saved_testing "${BUILD_TESTING}")
set(_nes_saved_input_tests "${RECOMP_INPUT_BUILD_TESTS}")
set(_nes_saved_audio_tests "${RECOMP_AUDIO_BUILD_TESTS}")
set(BUILD_TESTING OFF)
set(RECOMP_INPUT_BUILD_TESTS OFF)
set(RECOMP_AUDIO_BUILD_TESTS OFF)
foreach(_provider mod persistence input diagnostics audio)
    add_subdirectory("${NESRECOMP_SHARED_CORE_ROOT}/recomp-${_provider}-core"
                     "${CMAKE_BINARY_DIR}/shared/${_provider}" EXCLUDE_FROM_ALL)
endforeach()
set(BUILD_TESTING "${_nes_saved_testing}")
set(RECOMP_INPUT_BUILD_TESTS "${_nes_saved_input_tests}")
set(RECOMP_AUDIO_BUILD_TESTS "${_nes_saved_audio_tests}")
# recomp-presentation-core: its header-only PNG writer (retro_presentation/png.h)
# for every target, and its borrowed-renderer SDL2 backend (src/sdl2.c: picture
# upload, sharp-bilinear copy), which nesrecomp_cyc_enable_sdl compiles into
# SDL hosts. Its C++ layout/GL library is not used here.
add_library(nes_presentation_core INTERFACE)
target_include_directories(nes_presentation_core INTERFACE
    "${NESRECOMP_SHARED_CORE_ROOT}/recomp-presentation-core/include")
add_library(nes_shared_runtime INTERFACE)
# recomp-audio-core: the SDL host's clock-domain bridge to the audio device (cyc_sdl.c).
target_link_libraries(nes_shared_runtime INTERFACE recomp-mod-core::core
    recomp-persistence-core::core recomp-input::core recomp-diagnostics-core::core
    recomp-audio::core nes_presentation_core)
# Existing standalone fixtures compile the same production source files.
link_libraries(nes_shared_runtime)
