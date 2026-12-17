# cspell:words multiconfig
#[===================================================================[
   Options and sanity checks.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)

option(xrpld "Build the xrpld executable" ON)
option(tests "Build the tests" ON)
option(benchmark "Build the benchmarks" ON)
option(rust "Build the Rust crates and the C++ code that depends on them" OFF)
option(assert "Enable asserts, even in Release builds" OFF)
option(werr "Treat warnings as errors" OFF)
option(wextra "Enable extra warnings (GCC and Clang only)" ON)
option(unity "Do a unity build" OFF)
option(static "Link libstdc++ statically (Linux only)" ON)
option(jemalloc "Use jemalloc instead of the system memory allocator" OFF)
option(rocksdb "Enable the RocksDB backend" ON)
option(coverage "Instrument the build and add the 'coverage' target" OFF)
set(coverage_format
    "html-details"
    CACHE STRING
    "Format of the coverage report: html-details, html, xml, json, lcov or txt"
)
set(coverage_extra_args "" CACHE STRING "Additional arguments for gcovr")
option(voidstar "Enable Antithesis instrumentation" OFF)
option(perf "Keep the frame pointers, for profiling with perf" OFF)
option(profile "Instrument the build for gprof (Linux only)" OFF)
option(thread_safety_analysis "Enable Clang's thread safety analysis" OFF)
option(
    single_io_service_thread
    "Run the I/O context on a single thread, which helps debugging"
    OFF
)
option(
    beast_no_unit_test_inline
    "Keep the unit test definitions out of the global table"
    OFF
)
option(
    boost_show_deprecated
    "Disable the deprecated Boost APIs, to find their uses"
    OFF
)
option(validator_keys "Build the validator-keys tool" OFF)
option(docs_only "Configure only the 'docs' target" OFF)
# Every header is compiled on its own,
# as the main file of its own compile_commands.json entry,
# which lets clang-tidy, clangd and IDEs analyse a header's own includes.
# The objects are built only by 'verify-headers'.
option(
    verify_headers
    "Add the 'verify-headers' target, compiling every header on its own"
    ON
)
set(UNIT_TEST_REFERENCE_FEE
    "10"
    CACHE STRING
    "Reference fee used by the embedded unit tests"
)

get_property(is_multiconfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)

# Only Debug and Release are supported.
if(is_multiconfig)
    set(CMAKE_CONFIGURATION_TYPES "Debug;Release" CACHE STRING "" FORCE)
else()
    unset(CMAKE_CONFIGURATION_TYPES CACHE)
    if(NOT CMAKE_BUILD_TYPE)
        message(STATUS "CMAKE_BUILD_TYPE not set, defaulting to Release")
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    elseif(NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$")
        message(
            FATAL_ERROR
            "Unsupported CMAKE_BUILD_TYPE '${CMAKE_BUILD_TYPE}', use Debug or Release"
        )
    endif()
endif()

if(is_linux)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(truncated_logs_default ON)
    else()
        set(truncated_logs_default OFF)
    endif()
    option(
        TRUNCATED_THREAD_NAME_LOGS
        "Warn about thread names that Linux truncates (Linux only, ON by default in Debug)"
        ${truncated_logs_default}
    )
endif()

if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
    message(
        FATAL_ERROR
        "In-source builds are not allowed. Remove CMakeCache.txt and CMakeFiles "
        "from ${PROJECT_SOURCE_DIR} and configure in a separate directory."
    )
endif()

if(is_llvm_clang AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "This project requires Clang 16 or later")
elseif(is_gcc AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 12)
    message(FATAL_ERROR "This project requires GCC 12 or later")
elseif(is_msvc AND CMAKE_GENERATOR_PLATFORM STREQUAL "Win32")
    message(FATAL_ERROR "32-bit Visual Studio builds are not supported")
endif()

# A Nix compiler is only meant to be used from a managed environment:
# the xrpld dev shell (which exports XRPL_DEVSHELL) or the CI image.
# Using one from a bare shell usually means a leaked toolchain
# (picked up via PATH or a Conan profile) and leads to confusing breakage,
# so fail early with guidance.
if(is_nix_compiler AND NOT is_ci_image AND NOT DEFINED ENV{XRPL_DEVSHELL})
    message(
        FATAL_ERROR
        "A Nix compiler (${CMAKE_CXX_COMPILER}) is being used outside the xrpld "
        "dev shell. Enter it with `nix develop` (see docs/build/nix.md) before "
        "configuring the build."
    )
endif()

if(coverage AND NOT is_multiconfig AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(FATAL_ERROR "coverage=ON requires CMAKE_BUILD_TYPE=Debug")
endif()

if((perf OR profile) AND is_msvc)
    message(FATAL_ERROR "perf=ON and profile=ON are not supported with MSVC")
endif()
if(profile AND NOT is_linux)
    message(FATAL_ERROR "profile=ON is only supported on Linux")
endif()
if(thread_safety_analysis AND NOT is_any_clang)
    message(FATAL_ERROR "thread_safety_analysis=ON requires Clang")
endif()

if(voidstar)
    if(NOT (is_llvm_clang AND is_linux AND is_amd64))
        message(FATAL_ERROR "voidstar=ON requires Clang on Linux amd64")
    endif()
    if(NOT is_multiconfig AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        message(FATAL_ERROR "voidstar=ON requires CMAKE_BUILD_TYPE=Debug")
    endif()
endif()

if(jemalloc AND SANITIZERS_ENABLED)
    # The sanitizer runtimes intercept the system allocator,
    # which jemalloc would replace.
    message(
        FATAL_ERROR
        "jemalloc=ON cannot be used in a sanitizer build (SANITIZERS=${SANITIZERS})"
    )
endif()

# Shared libraries would need export declarations on Windows,
# and static OpenSSL produces odd linker errors on macOS.
if(BUILD_SHARED_LIBS AND NOT is_linux)
    message(FATAL_ERROR "BUILD_SHARED_LIBS=ON is only supported on Linux")
endif()

if(unity)
    set(CMAKE_UNITY_BUILD ON)
    if(NOT is_ci)
        set(CMAKE_UNITY_BUILD_BATCH_SIZE 15)
    endif()
endif()
