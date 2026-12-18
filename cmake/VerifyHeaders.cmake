#[===================================================================[
   Header verification: compile every header on its own.

   Our normal build only ever compiles `.cpp` files,
   so a header is only ever checked through whatever translation unit happens to include it.
   Compiling the header itself - rather than a `.cpp` wrapper that includes it -
   gives two checks at once:
     * the compiler fails if the header is not self-contained; and
     * the header is the *main file* of its `compile_commands.json` entry,
       so clang-tidy's misc-include-cleaner analyses (and can --fix) the header's own includes,
       which it never does for headers a main file includes.

   The objects are never linked anywhere,
   and are built only by the 'verify-headers' target.
#]===================================================================]

include_guard(GLOBAL)
include(Options)

if(verify_headers)
    add_custom_target(verify-headers)
endif()

# Verify that the headers under headers_dir compile on their own,
# with the compile environment of target.
# The usage requirements are copied through generator expressions
# (an executable cannot be linked),
# so they also capture requirements added after this call.
# Call repeatedly to add more directories.
#
# xrpl_verify_headers(target headers_dir)
function(xrpl_verify_headers target headers_dir)
    if(NOT verify_headers)
        return()
    endif()

    # .ipp files are fragments of their owning header, verified through it.
    file(
        GLOB_RECURSE headers
        CONFIGURE_DEPENDS
        "${headers_dir}/*.h"
        "${headers_dir}/*.hpp"
    )
    # A directory without headers has nothing to verify,
    # and an object library without sources is an error.
    if(NOT headers)
        return()
    endif()

    set(verify ${target}.verify)
    if(NOT TARGET ${verify})
        add_library(${verify} OBJECT EXCLUDE_FROM_ALL)
        # A unity build could satisfy a missing include from a preceding header.
        set_target_properties(${verify} PROPERTIES UNITY_BUILD OFF)
        target_include_directories(
            ${verify}
            PRIVATE $<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>
        )
        target_compile_definitions(
            ${verify}
            PRIVATE $<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>
        )
        target_compile_options(
            ${verify}
            PRIVATE $<TARGET_PROPERTY:${target},COMPILE_OPTIONS>
        )
        target_link_libraries(
            ${verify}
            PRIVATE $<TARGET_PROPERTY:${target},LINK_LIBRARIES>
        )
        add_dependencies(verify-headers ${verify})
    endif()

    # LANGUAGE CXX compiles a header as a translation unit instead of precompiling it.
    # On its own, a header legitimately has `#pragma once` in the main file
    # and entities nothing in the translation unit uses.
    set_source_files_properties(
        ${headers}
        PROPERTIES
            LANGUAGE CXX
            COMPILE_OPTIONS
                "-Wno-pragma-once-outside-header;-Wno-unused-const-variable;-Wno-unused-function"
    )
    target_sources(${verify} PRIVATE ${headers})
endfunction()
