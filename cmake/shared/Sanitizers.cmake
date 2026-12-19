#[===================================================================[
   Apply the sanitizer flags built by the Conan profile.

   conan/profiles/sanitizers parses and validates the sanitizers and builds the flags.
   The Conan toolchain passes them in these variables:

   - SANITIZERS:                The active sanitizers, such as "address".
   - SANITIZERS_COMPILER_FLAGS: Space-separated compiler flags.
   - SANITIZERS_LINKER_FLAGS:   Space-separated linker flags.
   - DEPENDENCY_INCLUDE_DIRS:   The include folders of the Conan packages.

   The flags apply to every target created afterwards.
   The runtime options and suppressions in sanitizers/suppressions
   are compiled into every executable.
   With Clang, sanitizers/suppressions/sanitizer-ignorelist.txt is the ignore list.
   All these files are required.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)

if(NOT SANITIZERS)
    return()
endif()

message(STATUS "Sanitizers: ${SANITIZERS}")

separate_arguments(
    sanitizers_compiler_flags
    UNIX_COMMAND
    "${SANITIZERS_COMPILER_FLAGS}"
)
separate_arguments(
    sanitizers_linker_flags
    UNIX_COMMAND
    "${SANITIZERS_LINKER_FLAGS}"
)

set(suppressions_dir "${PROJECT_SOURCE_DIR}/sanitizers/suppressions")

if(is_any_clang)
    set(project_ignorelist "${suppressions_dir}/sanitizer-ignorelist.txt")
    if(NOT EXISTS "${project_ignorelist}")
        message(
            FATAL_ERROR
            "Sanitizer ignore list not found: ${project_ignorelist}"
        )
    endif()
    list(
        APPEND sanitizers_compiler_flags
        "-fsanitize-ignorelist=${project_ignorelist}"
    )

    # The check reports defined behavior, which the dependencies use by design.
    # The project compiles the headers of the dependencies,
    # so an ignore list turns the check off for them.
    if(SANITIZERS MATCHES "undefinedbehavior")
        list(
            APPEND sanitizers_compiler_flags
            -fsanitize=unsigned-integer-overflow
        )
        list(
            APPEND sanitizers_linker_flags
            -fsanitize=unsigned-integer-overflow
        )

        set(conan_ignorelist "[unsigned-integer-overflow]\n")
        foreach(include_dir IN LISTS DEPENDENCY_INCLUDE_DIRS)
            string(APPEND conan_ignorelist "src:${include_dir}/*\n")
        endforeach()
        set(conan_ignorelist_path
            "${PROJECT_BINARY_DIR}/sanitizer-ignorelist-conan.txt"
        )
        file(
            CONFIGURE
            OUTPUT "${conan_ignorelist_path}"
            CONTENT "${conan_ignorelist}"
            @ONLY
        )
        list(
            APPEND sanitizers_compiler_flags
            "-fsanitize-ignorelist=${conan_ignorelist_path}"
        )
    endif()
endif()

message(STATUS "  Compile flags: ${sanitizers_compiler_flags}")
message(STATUS "  Link flags: ${sanitizers_linker_flags}")
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${sanitizers_compiler_flags}>")
add_library(sanitizers INTERFACE)
target_link_options(sanitizers INTERFACE ${sanitizers_linker_flags})
link_libraries(sanitizers)

# Compile the runtime options and suppressions of each active sanitizer
# into every executable through the runtime's default hooks,
# so that an installed binary needs no files and no *SAN_OPTIONS.
# The variables still override them.
set(hook_names)
if(SANITIZERS MATCHES "address")
    list(APPEND hook_names asan lsan)
endif()
if(SANITIZERS MATCHES "thread")
    list(APPEND hook_names tsan)
endif()
if(SANITIZERS MATCHES "undefinedbehavior")
    list(APPEND hook_names ubsan)
endif()
if(SANITIZERS MATCHES "memory")
    list(APPEND hook_names msan)
endif()

foreach(name IN LISTS hook_names)
    set(options_file "${suppressions_dir}/runtime-${name}-options.txt")
    set_property(
        DIRECTORY
        APPEND
        PROPERTY CMAKE_CONFIGURE_DEPENDS "${options_file}"
    )
    file(STRINGS "${options_file}" options)
    if(name STREQUAL "asan" AND is_gcc)
        list(APPEND options "alloc_dealloc_mismatch=0")
    endif()
    list(JOIN options ":" options)
    # The MSan runtime has no suppressions.
    if(name STREQUAL "msan")
        set(has_suppressions 0)
        set(suppressions "")
    else()
        set(has_suppressions 1)
        set(suppressions_file "${suppressions_dir}/${name}.supp")
        set_property(
            DIRECTORY
            APPEND
            PROPERTY CMAKE_CONFIGURE_DEPENDS "${suppressions_file}"
        )
        file(READ "${suppressions_file}" suppressions)
    endif()

    set(hooks_file "${PROJECT_BINARY_DIR}/sanitizer_hooks_${name}.cpp")
    configure_file(
        "${CMAKE_CURRENT_LIST_DIR}/SanitizerHooks.cpp.in"
        "${hooks_file}"
        @ONLY
    )
    target_sources(
        sanitizers
        INTERFACE
            "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:${hooks_file}>"
    )
endforeach()
message(STATUS "  Default options and suppressions: ${hook_names}")
