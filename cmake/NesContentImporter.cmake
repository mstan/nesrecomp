# Build a host-native, self-contained Python importer for a declared donor.
function(nesrecomp_content_importer target name)
    cmake_parse_arguments(ARG "" "ENTRY" "INPUTS;PYTHON_PATHS;EXCLUDE" ${ARGN})
    set(core "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../external/shared-cores/recomp-compression-core")
    if(NOT EXISTS "${core}/tools/freeze_python.py")
        message(FATAL_ERROR "Initialize the engine's compression core submodule")
    endif()
    set(work "${CMAKE_BINARY_DIR}/${name}_build")
    set(dist "${CMAKE_BINARY_DIR}/${name}_dist")
    set(exe "${dist}/${name}${CMAKE_EXECUTABLE_SUFFIX}")
    set(options)
    foreach(path IN LISTS ARG_PYTHON_PATHS)
        list(APPEND options --paths "${path}")
    endforeach()
    foreach(module IN LISTS ARG_EXCLUDE)
        list(APPEND options --exclude-module "${module}")
    endforeach()
    file(GLOB decoder_sources CONFIGURE_DEPENDS "${core}/src/*.rs"
        "${core}/python/*.py" "${core}/tools/*.py")
    add_custom_command(OUTPUT "${exe}"
        COMMAND "${Python3_EXECUTABLE}" "${core}/tools/freeze_python.py"
            --work-dir "${work}/compression" -- --noconfirm --clean --onefile
            --name "${name}" --distpath "${dist}" --workpath "${work}/work"
            --specpath "${work}" ${options} "${ARG_ENTRY}"
        DEPENDS "${ARG_ENTRY}" ${ARG_INPUTS} ${decoder_sources}
            "${core}/Cargo.toml" "${core}/Cargo.lock" "${core}/LICENSE"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
    add_custom_target(${name}_helper DEPENDS "${exe}")
    add_dependencies(${target} ${name}_helper)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${exe}"
            "$<TARGET_FILE_DIR:${target}>/${name}${CMAKE_EXECUTABLE_SUFFIX}")
endfunction()
