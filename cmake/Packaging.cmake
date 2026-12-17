# cspell:words multiconfig
#[===================================================================[
   Linux packaging support: 'package' target.

   The packaging script (package/build_pkg.py) installs to FHS-standard paths
   (/usr/bin, /etc/xrpld, etc.) regardless of CMAKE_INSTALL_PREFIX,
   so no prefix guard is needed here.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)
include(Options)

if(NOT is_linux)
    message(
        STATUS
        "Packaging is only supported on Linux; 'package' target not available"
    )
    return()
endif()

set(pkg_release 1 CACHE STRING "Release number of the Linux package")

find_program(RPMBUILD_EXECUTABLE rpmbuild)
find_program(DPKG_BUILDPACKAGE_EXECUTABLE dpkg-buildpackage)

if(NOT (RPMBUILD_EXECUTABLE OR DPKG_BUILDPACKAGE_EXECUTABLE))
    message(
        STATUS
        "Neither rpmbuild nor dpkg-buildpackage found; 'package' target not available"
    )
    return()
endif()

if(NOT TARGET xrpld)
    message(STATUS "xrpld=ON is required; 'package' target not available")
    return()
endif()

if(NOT TARGET validator-keys)
    message(
        STATUS
        "validator_keys=ON is required; 'package' target not available"
    )
    return()
endif()

if(DPKG_BUILDPACKAGE_EXECUTABLE)
    set(pkg_type deb)
else()
    set(pkg_type rpm)
endif()

# A Release build with one sanitizer packages as the variant
# that names its compiler and sanitizer, asserts or not.
# Unquoted below, so an empty value adds no argument at all.
set(pkg_variant_option "")
set(pkg_sanitizer "")
if(SANITIZERS STREQUAL "address")
    set(pkg_sanitizer asan)
elseif(SANITIZERS STREQUAL "undefinedbehavior")
    set(pkg_sanitizer ubsan)
elseif(SANITIZERS STREQUAL "memory")
    set(pkg_sanitizer msan)
elseif(SANITIZERS STREQUAL "thread")
    set(pkg_sanitizer tsan)
elseif(SANITIZERS)
    message(
        STATUS
        "No package variant for sanitizers '${SANITIZERS}'; 'package' target not available"
    )
    return()
elseif(assert)
    set(pkg_variant_option --variant=assert)
endif()

if(pkg_sanitizer)
    # A multi-config build learns its configuration only at build time,
    # where build_pkg.py refuses a Debug variant.
    if(NOT is_multiconfig AND NOT CMAKE_BUILD_TYPE STREQUAL "Release")
        message(
            STATUS
            "Only a Release sanitizer build is packaged; 'package' target not available"
        )
        return()
    endif()
    set(pkg_variant_option
        --variant=${compiler_name}-$<LOWER_CASE:$<CONFIG>>-${pkg_sanitizer}
    )
endif()

add_custom_target(
    package
    COMMAND
        "${PROJECT_SOURCE_DIR}/package/build_pkg.py" --package-type=${pkg_type}
        "--build-dir=${PROJECT_BINARY_DIR}" --pkg-release=${pkg_release}
        ${pkg_variant_option} --channel=UNRELEASED
    WORKING_DIRECTORY "${PROJECT_BINARY_DIR}"
    DEPENDS xrpld validator-keys
    COMMENT "Building Linux ${pkg_type} package"
    VERBATIM
)
