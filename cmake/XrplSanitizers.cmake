#[===================================================================[
   Apply sanitizer flags built by the Conan profile.

   Parsing, validation, and flag construction are performed in conan/profiles/sanitizers.
   This module reads the following CMake variables injected by the Conan toolchain via extra_variables:

   - SANITIZERS:                The active sanitizers (e.g. "address,undefinedbehavior").
   - SANITIZERS_COMPILER_FLAGS: Space-separated compiler flags.
   - SANITIZERS_LINKER_FLAGS:   Space-separated linker flags.

   The flags are applied to the 'common' interface library which is linked to all targets in the project.

   The module also generates a source file with the default runtime options of each active sanitizer,
   which add_sanitizer_defaults() adds to an executable.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)

#[=[
Compile the default runtime options of the active sanitizers into an executable.

    add_sanitizer_defaults(<target>)
]=]
function(add_sanitizer_defaults target)
    if(SANITIZERS_ENABLED)
        target_sources(${target} PRIVATE "${sanitizer_defaults_source}")
    endif()
endfunction()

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

# Define the SANITIZERS macro for BuildInfo.cpp, plus one of XRPL_ASAN,
# XRPL_TSAN, XRPL_UBSAN and XRPL_MSAN per active sanitizer, so that code can
# test for a specific one with #ifdef instead of parsing the dot-joined
# SANITIZERS string.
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

set(sanitizer_suppressions_dir
    "${sanitizer_source_dir}"
    CACHE PATH
    "Directory of the sanitizer suppression files at run time"
)
# The path is single-quoted in the sanitizer options, and is a CMake list item.
if(sanitizer_suppressions_dir MATCHES "[';]")
    message(
        FATAL_ERROR
        "sanitizer_suppressions_dir cannot contain a single quote or a "
        "semicolon: ${sanitizer_suppressions_dir}"
    )
endif()

#[=[
Append the default-options hook of one sanitizer to 'sanitizer_default_hooks'
in the caller's scope.

    add_sanitizer_default_hook(<name> [<option>...])

Arguments:
    name:   asan, lsan, tsan or ubsan, as in the hook and file names.
    option: Options to add after those of the option file.
]=]
function(add_sanitizer_default_hook name)
    set(options_file "${sanitizer_source_dir}/runtime-${name}-options.txt")
    set_property(
        DIRECTORY
        APPEND
        PROPERTY CMAKE_CONFIGURE_DEPENDS "${options_file}"
    )
    file(STRINGS "${options_file}" options)
    # Quoted, because a sanitizer ends an unquoted value at a space.
    list(
        APPEND options
        ${ARGN}
        "suppressions='${sanitizer_suppressions_dir}/${name}.supp'"
    )
    list(JOIN options ":" options)
    # The options become a C++ string literal.
    string(REPLACE "\\" "\\\\" options "${options}")
    string(REPLACE "\"" "\\\"" options "${options}")
    string(
        APPEND sanitizer_default_hooks
        "\n"
        "// NOLINTNEXTLINE(bugprone-reserved-identifier, readability-identifier-naming) The sanitizer runtime sets this name.\n"
        "[[gnu::used, gnu::visibility(\"default\")]] char const*\n"
        "__${name}_default_options()\n"
        "{\n"
        "    return \"${options}\";\n"
        "}\n"
    )
    set(sanitizer_default_hooks "${sanitizer_default_hooks}" PARENT_SCOPE)
endfunction()

# Only the active sanitizers get a hook. The clang ASan and TSan runtimes also
# call the UBSan hook, and stop when its suppression file is missing.
set(sanitizer_default_hooks "")
if(enable_asan)
    # GCC reports a mismatch between the allocation functions of its runtime.
    set(asan_extra_options "")
    if(is_gcc)
        set(asan_extra_options "alloc_dealloc_mismatch=0")
    endif()
    add_sanitizer_default_hook(asan ${asan_extra_options})
    # An ASan build runs LeakSanitizer as well.
    add_sanitizer_default_hook(lsan)
endif()
if(enable_tsan)
    add_sanitizer_default_hook(tsan)
endif()
if(enable_ubsan)
    add_sanitizer_default_hook(ubsan)
endif()

set(sanitizer_defaults_source
    "${CMAKE_BINARY_DIR}/generated/SanitizerDefaults.cpp"
)
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/SanitizerDefaults.cpp.in"
    "${sanitizer_defaults_source}"
    @ONLY
)
message(STATUS "  Suppression files: ${sanitizer_suppressions_dir}")
