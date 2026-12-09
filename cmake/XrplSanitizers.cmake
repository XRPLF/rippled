#[===================================================================[
   Apply sanitizer flags built by the Conan profile.

   Parsing, validation, and flag construction are performed in conan/profiles/sanitizers.
   This module reads the following CMake variables injected by the Conan toolchain via extra_variables:

   - SANITIZERS:                The active sanitizers (e.g. "address,undefinedbehavior").
   - SANITIZERS_COMPILER_FLAGS: Space-separated compiler flags.
   - SANITIZERS_LINKER_FLAGS:   Space-separated linker flags.

   The flags are applied to the 'common' interface library which is linked to all targets in the project.

   The module also compiles the default runtime options and the suppressions of each active
   sanitizer into every executable.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)

if(NOT SANITIZERS_ENABLED)
    return()
endif()

message(STATUS "=== Configuring Sanitizers ===")
message(STATUS "  SANITIZERS: ${SANITIZERS}")
message(STATUS "  Compile flags: ${SANITIZERS_COMPILER_FLAGS}")
message(STATUS "  Link flags: ${SANITIZERS_LINKER_FLAGS}")

# GCC with sanitizers is incompatible with mold, gold, and lld linkers.
# Namely, the instrumented binary exceeds size limits imposed by these linkers.
if(is_gcc)
    set(use_mold OFF CACHE BOOL "Use mold linker" FORCE)
    set(use_gold OFF CACHE BOOL "Use gold linker" FORCE)
    set(use_lld OFF CACHE BOOL "Use lld linker" FORCE)
    message(
        STATUS
        "  Disabled mold, gold, and lld linkers for GCC with sanitizers"
    )
endif()

# Flags arrive as space-separated strings; split into CMake lists before use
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

target_compile_options(
    common
    INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:${sanitizers_compiler_flags}>
        $<$<COMPILE_LANGUAGE:C>:${sanitizers_compiler_flags}>
)
target_link_options(common INTERFACE ${sanitizers_linker_flags})

# The sanitizer files of the source tree.
set(sanitizer_source_dir "${CMAKE_SOURCE_DIR}/sanitizers/suppressions")

# This module appends -fsanitize-ignorelist=<path> for Clang builds.
# The ignorelist path contains CMAKE_SOURCE_DIR, so it must be set here, rather than in the Conan profile.
# GCC does not support -fsanitize-ignorelist.
if(is_any_clang)
    set(ignorelist_path "${sanitizer_source_dir}/sanitizer-ignorelist.txt")
    if(NOT EXISTS "${ignorelist_path}")
        message(
            FATAL_ERROR
            "Sanitizer ignorelist not found: ${ignorelist_path}"
        )
    endif()
    target_compile_options(
        common
        INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:-fsanitize-ignorelist=${ignorelist_path}>
            $<$<COMPILE_LANGUAGE:C>:-fsanitize-ignorelist=${ignorelist_path}>
    )
    message(STATUS "  Ignorelist: ${ignorelist_path}")
endif()

# Define the SANITIZERS macro for BuildInfo.cpp, plus one XRPL_<NAME> macro per
# active sanitizer, so that code can test for a specific one with #ifdef
# instead of parsing the dot-joined SANITIZERS string.
set(sanitizers_list)
if(SANITIZERS MATCHES "address")
    set(enable_asan ON)
    list(APPEND sanitizers_list "ASAN")
    target_compile_definitions(common INTERFACE XRPL_ASAN)
endif()
if(SANITIZERS MATCHES "thread")
    set(enable_tsan ON)
    list(APPEND sanitizers_list "TSAN")
    target_compile_definitions(common INTERFACE XRPL_TSAN)
endif()
if(SANITIZERS MATCHES "undefinedbehavior")
    set(enable_ubsan ON)
    list(APPEND sanitizers_list "UBSAN")
    target_compile_definitions(common INTERFACE XRPL_UBSAN)
endif()
if(SANITIZERS MATCHES "memory")
    list(APPEND sanitizers_list "MSAN")
    target_compile_definitions(common INTERFACE XRPL_MSAN)
endif()

if(sanitizers_list)
    list(JOIN sanitizers_list "." sanitizers_str)
    target_compile_definitions(common INTERFACE SANITIZERS=${sanitizers_str})
endif()

# Only the UBSan runtime of Clang 23 and later has a suppressions hook. The
# others read the file of the source tree, which is single-quoted in the option.
set(ubsan_suppressions_option "")
if(
    NOT (
        CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
        AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 23
    )
)
    if(sanitizer_source_dir MATCHES "'")
        message(
            FATAL_ERROR
            "The source directory cannot contain a single quote: ${sanitizer_source_dir}"
        )
    endif()
    set(ubsan_suppressions_option
        "suppressions='${sanitizer_source_dir}/ubsan.supp'"
    )
endif()

foreach(name IN ITEMS asan lsan tsan ubsan)
    set(options_file "${sanitizer_source_dir}/runtime-${name}-options.txt")
    set(suppressions_file "${sanitizer_source_dir}/${name}.supp")
    set_property(
        DIRECTORY
        APPEND
        PROPERTY
            CMAKE_CONFIGURE_DEPENDS "${options_file}" "${suppressions_file}"
    )
    file(READ "${options_file}" ${name}_options)
    file(READ "${suppressions_file}" ${name}_suppressions)
    # Each becomes a raw string literal.
    if("${${name}_options}${${name}_suppressions}" MATCHES "\\)xrpl\"")
        message(
            FATAL_ERROR
            "${options_file} and ${suppressions_file} cannot contain )xrpl\"."
        )
    endif()
endforeach()

set(sanitizer_defaults_source
    "${CMAKE_BINARY_DIR}/generated/SanitizerDefaults.cpp"
)
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/SanitizerDefaults.cpp.in"
    "${sanitizer_defaults_source}"
    @ONLY
)
# Every target links 'common', but only an executable gets the hooks.
target_sources(
    common
    INTERFACE
        "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:${sanitizer_defaults_source}>"
)
