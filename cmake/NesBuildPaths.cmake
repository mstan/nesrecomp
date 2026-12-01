# Build-machine paths stay out of what a build embeds.
#
# A compiler writes the paths it was given into the program: __FILE__ in
# asserts and log macros (libjuice's JLOG_*, for example), DWARF debug info
# when -g is on, and on MSVC the PDB path. Every directory a build compiles
# from is mapped to a fixed name instead (the title checkout is "."), so a
# program built on any machine carries "./nesrecomp/runner/cyc/cyc_host.c",
# "./build/_deps/...", never "G:/Temp/.../cyc_host.c". A debugger finds the
# sources with gdb "directory <checkout>" (and "directory <dir>" for an
# engine or build tree outside it, which is named "nesrecomp" or "build").
# Directory scope: call this at file scope before the targets and
# subdirectories it should cover are created.
#
#   nesrecomp_map_build_paths(<dir> <name> [<dir> <name> ...])
#
# GCC and Clang take -ffile-prefix-map (or the -fdebug-/-fmacro- pair on older
# compilers), MSVC takes /pathmap (which needs /experimental:deterministic)
# and links with /PDBALTPATH:<the PDB's file name> (not its path).
# A compiler with none of these builds unchanged and says so.
include_guard(GLOBAL)
include(CheckCCompilerFlag)

function(nesrecomp_map_build_paths)
    set(pairs "${ARGN}")
    list(LENGTH pairs n)
    math(EXPR odd "${n} % 2")
    if(odd)
        message(FATAL_ERROR "nesrecomp_map_build_paths: <dir> <name> pairs expected, got: ${ARGN}")
    endif()
    # The compiler's own tree (MinGW's headers in DWARF) on Windows hosts.
    if(WIN32 AND NOT MSVC AND CMAKE_C_COMPILER)
        get_filename_component(tc "${CMAKE_C_COMPILER}" DIRECTORY)
        get_filename_component(tc "${tc}/.." ABSOLUTE)
        list(APPEND pairs "${tc}" "toolchain")
    endif()
    # Each directory once, by its absolute and its real path.
    set(entries "")
    list(LENGTH pairs n)
    math(EXPR last "${n} - 2")
    foreach(i RANGE 0 ${last} 2)
        list(GET pairs ${i} dir)
        math(EXPR j "${i} + 1")
        list(GET pairs ${j} name)
        if(NOT dir OR NOT name)
            continue()
        endif()
        get_filename_component(abs "${dir}" ABSOLUTE)
        get_filename_component(real "${dir}" REALPATH)
        foreach(d IN ITEMS "${abs}" "${real}")
            string(LENGTH "${d}" len)
            math(EXPR key "100000 + ${len}")
            list(APPEND entries "${key}|${d}|${name}")
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES entries)
    # A directory inside another listed one (the engine submodule in a title
    # checkout, a build tree inside it) keeps its path relative to that one,
    # so a debugger finds every file from the enclosing checkout.
    set(kept "")
    foreach(e IN LISTS entries)
        string(REPLACE "|" ";" f "${e}")
        list(GET f 1 d)
        set(inside FALSE)
        foreach(o IN LISTS entries)
            string(REPLACE "|" ";" g "${o}")
            list(GET g 1 od)
            string(LENGTH "${od}/" olen)
            string(SUBSTRING "${d}/" 0 ${olen} head)
            if(NOT od STREQUAL d AND head STREQUAL "${od}/")
                set(inside TRUE)
            endif()
        endforeach()
        if(NOT inside)
            list(APPEND kept "${e}")
        endif()
    endforeach()
    set(entries "${kept}")
    list(SORT entries COMPARE NATURAL ORDER DESCENDING)

    set(lang "$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>")
    if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        check_c_compiler_flag("/experimental:deterministic /pathmap:C:/nesrecomp-check=build"
            NESRECOMP_HAS_PATHMAP)
        if(NESRECOMP_HAS_PATHMAP)
            # MSVC takes the first /pathmap that matches: longest first.
            add_compile_options("$<${lang}:/experimental:deterministic>")
            foreach(e IN LISTS entries)
                string(REPLACE "|" ";" f "${e}")
                list(GET f 1 d)
                list(GET f 2 name)
                add_compile_options("$<${lang}:/pathmap:${d}=${name}>")
            endforeach()
        else()
            message(STATUS "nesrecomp: this MSVC has no /pathmap; __FILE__ keeps build paths")
        endif()
        # The PDB's file name, not its path. Spelled through the target's own
        # PDB name: the Visual Studio generators escape a literal %_PDB%.
        add_link_options("/PDBALTPATH:$<TARGET_PDB_FILE_NAME:$<TARGET_PROPERTY:NAME>>")
        return()
    endif()
    set(prefix "")
    if(MSVC)  # clang-cl
        set(prefix "/clang:")
    endif()
    check_c_compiler_flag("${prefix}-ffile-prefix-map=/nesrecomp-check=build" NESRECOMP_HAS_FILE_PREFIX_MAP)
    set(kinds "")
    if(NESRECOMP_HAS_FILE_PREFIX_MAP)
        set(kinds file)
    else()
        check_c_compiler_flag("${prefix}-fdebug-prefix-map=/nesrecomp-check=build" NESRECOMP_HAS_DEBUG_PREFIX_MAP)
        check_c_compiler_flag("${prefix}-fmacro-prefix-map=/nesrecomp-check=build" NESRECOMP_HAS_MACRO_PREFIX_MAP)
        if(NESRECOMP_HAS_DEBUG_PREFIX_MAP)
            list(APPEND kinds debug)
        endif()
        if(NESRECOMP_HAS_MACRO_PREFIX_MAP)
            list(APPEND kinds macro)
        endif()
    endif()
    if(NOT kinds)
        message(STATUS "nesrecomp: ${CMAKE_C_COMPILER_ID} has no prefix maps; the program keeps build paths")
        return()
    endif()
    # GCC and Clang take the last option that matches: shortest first.
    list(REVERSE entries)
    foreach(e IN LISTS entries)
        string(REPLACE "|" ";" f "${e}")
        list(GET f 1 d)
        list(GET f 2 name)
        foreach(k IN LISTS kinds)
            add_compile_options("$<${lang}:${prefix}-f${k}-prefix-map=${d}=${name}>")
        endforeach()
    endforeach()
endfunction()
