include(GoogleTest)

# Test requirements.
find_package(GTest REQUIRED)

# A single gtest binary, xrpl_tests,
# built from one object library per source directory below.
# Each directory's headers are reachable only through its own target,
# as <tests/libxrpl/<dir>/...>,
# so a test that needs another directory's headers has to link that directory's target:
# the dependencies between test directories are declared in this file and nowhere else,
# the same way the libxrpl modules declare theirs.
# The shared `helpers` directory is available to every other directory without declaring it.
#
# The object libraries link their dependencies only to compile against them.
# Their object files go into the binary as sources,
# so the binary links each library exactly once;
# linking the object libraries themselves would repeat every dependency on the link line,
# which the Apple linker rejects.
add_executable(xrpl_tests main.cpp)
patch_nix_binary(xrpl_tests)
set_target_properties(
    xrpl_tests
    PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}"
)
target_link_libraries(xrpl_tests PRIVATE GTest::gtest GTest::gmock xrpl.libxrpl)
if(rust)
    target_link_libraries(xrpl_tests PRIVATE rs_hello_world_cxxbridge)
endif()

# Compile ${CMAKE_CURRENT_SOURCE_DIR}/${name} into the object library xrpl.tests.${name},
# expose its headers under their canonical path,
# verify them against that target,
# and add the objects to xrpl_tests.
#
# xrpl_add_test_dir(name)
function(xrpl_add_test_dir name)
    set(target xrpl.tests.${name})
    file(
        GLOB_RECURSE sources
        CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${name}/*.cpp"
    )
    if(NOT rust)
        # Tests of the Rust interop include generated cxxbridge headers,
        # which do not exist without the crates,
        # so keep them out of the build tree entirely.
        # They are named `Rust<something>.cpp`.
        list(FILTER sources EXCLUDE REGEX "/Rust[^/]*\\.cpp$")
    endif()
    add_library(${target} OBJECT ${sources})
    target_link_libraries(
        ${target}
        PRIVATE GTest::gtest GTest::gmock xrpl.libxrpl
    )
    if(NOT name STREQUAL "helpers")
        target_link_libraries(${target} PRIVATE xrpl.tests.helpers)
    endif()
    xrpl_isolate_headers(
        ${target}
        "${PROJECT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/${name}"
        PUBLIC
    )
    # The test headers are not in modules,
    # so verify them against their own target's compile environment.
    xrpl_verify_headers(${target} "${CMAKE_CURRENT_SOURCE_DIR}/${name}")
    target_sources(xrpl_tests PRIVATE $<TARGET_OBJECTS:${target}>)
endfunction()

# The shared helpers first, since every other directory links them.
xrpl_add_test_dir(helpers)

# The CSF (Consensus Simulation Framework), used by the consensus tests.
# The consensus engine itself lives in libxrpl,
# so no xrpld sources or include paths are needed here.
xrpl_add_test_dir(csf)

# One source subdirectory per module.
# Network unit tests are currently not supported on Windows.
set(test_modules
    basics
    beast
    consensus
    core
    crypto
    json
    ledger
    nodestore
    peerfinder
    protocol
    rdb
    resource
    shamap
    tx
    protocol_autogen
    server
)
if(NOT is_windows)
    list(APPEND test_modules net)
endif()
foreach(module IN LISTS test_modules)
    xrpl_add_test_dir(${module})
endforeach()

# Dependencies between test directories, beyond the shared helpers.
target_link_libraries(xrpl.tests.consensus PRIVATE xrpl.tests.csf)
if(rust)
    target_link_libraries(xrpl.tests.basics PRIVATE rs_hello_world_cxxbridge)
endif()

# A shared libxrpl hashes in its static initializers,
# before xrpl_tests can install the OpenSSL allocation counter,
# so the tests that need the counter skip.
if(BUILD_SHARED_LIBS)
    target_compile_definitions(
        xrpl.tests.protocol
        PRIVATE XRPL_TESTS_SHARED_LIBXRPL
    )
endif()

gtest_discover_tests(xrpl_tests DISCOVERY_TIMEOUT 60)
