#[===================================================================[
   Apply sanitizer flags built by the Conan profile.

   Parsing, validation, and flag construction are performed in conan/profiles/sanitizers.
   This module reads the following CMake variables injected by the Conan toolchain via extra_variables:

   - SANITIZERS:                The active sanitizers (e.g. "address,undefinedbehavior").
   - SANITIZERS_COMPILER_FLAGS: Space-separated compiler flags.
   - SANITIZERS_LINKER_FLAGS:   Space-separated linker flags.

   The flags are applied to the 'common' interface library which is linked to all targets in the project.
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

# The check reports defined behavior, which the dependencies use by design.
if(is_any_clang AND SANITIZERS MATCHES "undefinedbehavior")
    set(xrpld_only_flag "-fsanitize=unsigned-integer-overflow")
    list(APPEND sanitizers_compiler_flags "${xrpld_only_flag}")
    list(APPEND sanitizers_linker_flags "${xrpld_only_flag}")
    message(STATUS "  xrpld only: ${xrpld_only_flag}")

    # xrpld compiles the headers of the dependencies, so an ignore list turns
    # the check off for them. conanfile.py puts the include folders of the
    # packages in DEPENDENCY_INCLUDE_DIRS.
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
    message(STATUS "  Conan ignorelist: ${conan_ignorelist_path}")
endif()

target_compile_options(
    common
    INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:${sanitizers_compiler_flags}>
        $<$<COMPILE_LANGUAGE:C>:${sanitizers_compiler_flags}>
)
target_link_options(common INTERFACE ${sanitizers_linker_flags})

# This module appends -fsanitize-ignorelist=<path> for Clang builds.
# The ignorelist path contains PROJECT_SOURCE_DIR, so it must be set here, rather than in the Conan profile.
# GCC does not support -fsanitize-ignorelist.
if(is_any_clang)
    set(ignorelist_path
        "${PROJECT_SOURCE_DIR}/sanitizers/suppressions/sanitizer-ignorelist.txt"
    )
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
    set(enable_msan ON)
    list(APPEND sanitizers_list "MSAN")
    target_compile_definitions(common INTERFACE XRPL_MSAN)
    # Off until the csf scheduler and the aged unordered containers are fixed.
    target_compile_options(common INTERFACE -fno-sanitize-memory-use-after-dtor)
endif()

if(sanitizers_list)
    list(JOIN sanitizers_list "." sanitizers_str)
    target_compile_definitions(common INTERFACE SANITIZERS=${sanitizers_str})
endif()

# Compile the runtime options and suppressions of each active sanitizer into
# every executable through the runtime's default hooks, so that an installed
# binary needs no files and no *SAN_OPTIONS. The variables still override them.
set(hook_names)
if(enable_asan)
    list(APPEND hook_names asan lsan)
endif()
if(enable_tsan)
    list(APPEND hook_names tsan)
endif()
if(enable_ubsan)
    list(APPEND hook_names ubsan)
endif()
if(enable_msan)
    list(APPEND hook_names msan)
endif()

set(suppressions_dir "${PROJECT_SOURCE_DIR}/sanitizers/suppressions")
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
        common
        INTERFACE
            "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:${hooks_file}>"
    )
endforeach()
message(STATUS "  Default options and suppressions: ${hook_names}")
