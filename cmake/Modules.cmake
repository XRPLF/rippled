# cspell:words mklink
#[===================================================================[
   Modules: libraries whose headers cannot include each other's,
   unless they come through linked libraries.
#]===================================================================]

include_guard(GLOBAL)
include(GNUInstallDirs)
include(VerifyHeaders)

# Expose the headers in dir to target,
# included as `<relative path from root to dir>/...`,
# without exposing anything else under root.
# A symlink to dir, at the same relative path under a directory of the target's own,
# is added to its include path.
# Keep the location in sync with ExcludeHeaderFilterRegex in .clang-tidy.
#
# xrpl_isolate_headers(target root dir scope)
function(xrpl_isolate_headers target root dir scope)
    cmake_path(RELATIVE_PATH dir BASE_DIRECTORY "${root}" OUTPUT_VARIABLE path)
    set(include_dir "${CMAKE_CURRENT_BINARY_DIR}/modules/${target}")
    set(link "${include_dir}/${path}")
    cmake_path(GET link PARENT_PATH parent)
    file(MAKE_DIRECTORY "${parent}")
    if(NOT CMAKE_HOST_WIN32)
        file(CREATE_LINK "${dir}" "${link}" SYMBOLIC)
    elseif(NOT IS_SYMLINK "${link}")
        # Symlinks need administrator privileges on Windows, junctions don't.
        file(TO_NATIVE_PATH "${dir}" native_dir)
        file(TO_NATIVE_PATH "${link}" native_link)
        execute_process(
            COMMAND cmd.exe /c mklink /J "${native_link}" "${native_dir}"
            OUTPUT_QUIET
        )
    endif()
    if(NOT IS_SYMLINK "${link}")
        message(FATAL_ERROR "Failed to create a link to ${dir} at ${link}")
    endif()
    target_include_directories(
        ${target}
        ${scope}
        "$<BUILD_INTERFACE:${include_dir}>"
    )
endfunction()

# Create the OBJECT library xrpl.lib<parent>.<name>,
# with sources in src/lib<parent>/<name> and headers in include/<parent>/<name>.
#
# xrpl_add_module(parent name)
function(xrpl_add_module parent name)
    set(target xrpl.lib${parent}.${name})
    set(public_dir "${PROJECT_SOURCE_DIR}/include/${parent}/${name}")
    set(private_dir "${PROJECT_SOURCE_DIR}/src/lib${parent}/${name}")

    add_library(${target} OBJECT)
    file(GLOB_RECURSE sources CONFIGURE_DEPENDS "${private_dir}/*.cpp")
    target_sources(${target} PRIVATE ${sources})
    target_include_directories(
        ${target}
        PUBLIC "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    )
    xrpl_isolate_headers(
        ${target}
        "${PROJECT_SOURCE_DIR}/include"
        "${public_dir}"
        PUBLIC
    )
    xrpl_isolate_headers(
        ${target}
        "${PROJECT_SOURCE_DIR}/src"
        "${private_dir}"
        PRIVATE
    )

    # The generated protocol_autogen headers are deliberately exempt from clang-tidy,
    # which checks the verified headers.
    if(NOT name STREQUAL "protocol_autogen")
        xrpl_verify_headers(${target} "${public_dir}")
        xrpl_verify_headers(${target} "${private_dir}")
    endif()
endfunction()
