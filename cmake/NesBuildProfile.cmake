# How hard the compiler works on a game build: an engine property, not a
# title's. NESRECOMP_BUILD_PROFILE
#   quick   (default) day-to-day builds: the optimized configurations compile
#           with -O1 (MSVC /O1), which turns a 10 to 35 minute -O3 build of the
#           generated code into a few minutes and still runs at full speed;
#   release the heavy setting for published builds: CMake's own Release flags
#           (-O3, MSVC /O2), unchanged.
# A title may override it only through this cache setting; none sets one.
# Directory scope: include at file scope before the targets it should cover.
include_guard(GLOBAL)

set(NESRECOMP_BUILD_PROFILE "quick" CACHE STRING
    "quick: fast compile for day-to-day builds (default); release: full optimization for published builds")
set_property(CACHE NESRECOMP_BUILD_PROFILE PROPERTY STRINGS quick release)
if(NOT NESRECOMP_BUILD_PROFILE MATCHES "^(quick|release)$")
    message(FATAL_ERROR "NESRECOMP_BUILD_PROFILE must be quick or release (got '${NESRECOMP_BUILD_PROFILE}')")
endif()
# A single-configuration build without a type would not optimize at all.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (NESRECOMP_BUILD_PROFILE decides the optimization)" FORCE)
endif()

if(NESRECOMP_BUILD_PROFILE STREQUAL "quick")
    foreach(lang C CXX)
        foreach(config RELEASE RELWITHDEBINFO MINSIZEREL)
            set(flags "${CMAKE_${lang}_FLAGS_${config}}")
            if(MSVC AND CMAKE_${lang}_COMPILER_ID STREQUAL "MSVC")
                string(REGEX REPLACE "(^| )/O[12sxt]( |$)" "\\1/O1\\2" flags "${flags}")
                string(REGEX REPLACE "(^| )/Ob[23]( |$)" "\\1/Ob1\\2" flags "${flags}")
            else()
                string(REGEX REPLACE "(^| )-O([23s]|fast)( |$)" "\\1-O1\\3" flags "${flags}")
            endif()
            set(CMAKE_${lang}_FLAGS_${config} "${flags}")
        endforeach()
    endforeach()
endif()
message(STATUS "nesrecomp: build profile ${NESRECOMP_BUILD_PROFILE} (${CMAKE_BUILD_TYPE}${CMAKE_CONFIGURATION_TYPES}: "
               "C flags '${CMAKE_C_FLAGS_RELEASE}')")
