# Shared Mega Man family content (content/megaman/README.md).
#
# Not part of the engine core: nothing here is compiled into a title unless it
# asks. A Mega Man title includes this file after runner/cyc/project.cmake and
# names the pieces it uses:
#
#   include("${NESRECOMP_ROOT}/content/megaman/megaman.cmake")
#   nesrecomp_megaman_content(<target> [PROTOMAN_ATLAS] [MM4_BACKPORTS])
#
#   PROTOMAN_ATLAS  the Proto Man sprite atlas built from the title's own
#                   credited package art (cyc_protoman_atlas.h)
#   MM4_BACKPORTS   the player's Mega Man 4 (USA) image as a donor
#                   (cyc_mm4_donor.h), the charge-shot data read from it
#                   (cyc_mm4_charge_data.h) and its sound-effect driver
#                   (cyc_mm4_audio.h)
include_guard(GLOBAL)
set(NESRECOMP_MEGAMAN_CONTENT_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(nesrecomp_megaman_content target)
    cmake_parse_arguments(MMC "PROTOMAN_ATLAS;MM4_BACKPORTS" "" "" ${ARGN})
    if(MMC_UNPARSED_ARGUMENTS OR NOT (MMC_PROTOMAN_ATLAS OR MMC_MM4_BACKPORTS))
        message(FATAL_ERROR "nesrecomp_megaman_content(${target} [PROTOMAN_ATLAS] [MM4_BACKPORTS]): "
                            "name at least one piece; unknown arguments: ${MMC_UNPARSED_ARGUMENTS}")
    endif()
    set(dir "${NESRECOMP_MEGAMAN_CONTENT_DIR}")
    if(MMC_PROTOMAN_ATLAS)
        target_sources(${target} PRIVATE "${dir}/cyc_protoman_atlas.c")
    endif()
    if(MMC_MM4_BACKPORTS)
        target_sources(${target} PRIVATE "${dir}/cyc_mm4_donor.c" "${dir}/cyc_mm4_charge_data.c"
                                          "${dir}/cyc_mm4_audio.c")
    endif()
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()
