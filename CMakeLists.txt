cmake_minimum_required(VERSION 4.0)

# Must be set before project(),
# which consumes it when configuring the compiler and SDK.
# A user-provided -DCMAKE_OSX_DEPLOYMENT_TARGET still takes precedence.
# CMAKE_SYSTEM_NAME is not known yet, so CMAKE_HOST_SYSTEM_NAME is used instead.
# When it is bumped to >=26.0, the FastFloat dependency won't be needed anymore.
if(
    CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin"
    AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET
)
    set(CMAKE_OSX_DEPLOYMENT_TARGET
        "15.0"
        CACHE STRING
        "Minimum macOS deployment version"
    )
endif()

project(xrpl LANGUAGES C CXX)

# Prepended, so that a parent project's modules cannot shadow ours.
list(
    PREPEND CMAKE_MODULE_PATH
    "${PROJECT_SOURCE_DIR}/cmake"
    "${PROJECT_SOURCE_DIR}/cmake/shared"
)

include(Options)
include(Coverage)
include(Ccache)
include(Settings)
include(Linker)
include(Sanitizers)

include(Docs)
if(docs_only)
    return()
endif()

include(Dependencies)
include(Modules)
include(PatchNixBinary)
include(Protobuf)
include(VerifyHeaders)
include(Version)
add_subdirectory(codegen)

# Generated sources clang-tidy needs, see docs/cpp/clang-tidy.md.
add_custom_target(tidy_prerequisites)
if(rust)
    add_subdirectory(crates)
endif()

add_subdirectory(src/libxrpl)
add_dependencies(tidy_prerequisites xrpl.libpb)
if(xrpld)
    add_subdirectory(src/xrpld)
endif()
include(Install)
include(ValidatorKeys)
include(Packaging)

if(tests)
    include(CTest)
    add_subdirectory(src/tests/libxrpl)
    add_subdirectory(src/tests/xrpld)
endif()
if(benchmark)
    add_subdirectory(src/benchmarks/libxrpl)
endif()

separate_arguments(extra_args NATIVE_COMMAND "${coverage_extra_args}")
add_coverage_report(
    coverage
    FORMAT ${coverage_format}
    EXCLUDE
        src/test/
        src/tests/
        src/benchmarks/
        include/xrpl/beast/test/
        include/xrpl/beast/unit_test/
        "${PROJECT_BINARY_DIR}/pb-xrpl.libpb/"
    DEPENDS xrpld xrpl_tests xrpld_tests
    EXTRA_ARGS ${extra_args}
)
