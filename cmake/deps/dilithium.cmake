include(FetchContent)

# Pin to an explicit commit, not a moving branch ref. Bumping this SHA is a
# supply-chain decision that must be reviewed; never revert to a branch tag
# here. 3032292 is pq-crystals/dilithium@444cdcc84eb36b66fe27b3a2529ee48f6d8150c2
# plus one commit that touches only ref/Makefile; every file this build
# compiles is byte-identical to upstream.
#   https://github.com/XRPLF/dilithium/commit/3032292cfd4d94e0df9bd49a0098669ca9166aa1
#
# Only the sources are fetched (SOURCE_SUBDIR names a directory that does not
# exist, so the project's own CMakeLists.txt is not added). CMake compiles them
# below, so the build needs no make and works with MSVC.
FetchContent_Declare(
    dilithium_src
    GIT_REPOSITORY https://github.com/XRPLF/dilithium.git
    GIT_TAG 3032292cfd4d94e0df9bd49a0098669ca9166aa1
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(dilithium_src)

# The reference code keeps its own style. clang-tidy takes the nearest
# .clang-tidy, so this one keeps xrpld's checks off the fetched sources, which
# CI's full clang-tidy run would otherwise reach through compile_commands.json.
file(WRITE "${dilithium_src_SOURCE_DIR}/.clang-tidy" "Checks: '-*'\n")

set(dilithium_ref_dir "${dilithium_src_SOURCE_DIR}/ref")

# The same objects the pinned ref/Makefile puts in libfips202_ref.a and
# libdilithium2_ref.a, with fips202.c built once and linked from the second.
# Both targets take their compiler flags from Xrpl::common. They are OBJECT
# libraries, as the libxrpl modules are: cmake/XrplCore.cmake adds their
# objects to xrpl.libxrpl, so the installed libxrpl carries the pqcrystals_*
# symbols for a consumer that links it. A target that links these libraries
# gets their include directories and definitions, not a second copy of the
# objects.
add_library(dilithium_fips202_ref OBJECT "${dilithium_ref_dir}/fips202.c")
# SYSTEM: the reference headers follow their own style, so warnings and
# clang-tidy findings in them are not reported against xrpld.
target_include_directories(
    dilithium_fips202_ref
    SYSTEM
    PUBLIC "${dilithium_ref_dir}"
)

add_library(
    dilithium_dilithium2_ref
    OBJECT
    "${dilithium_ref_dir}/sign.c"
    "${dilithium_ref_dir}/packing.c"
    "${dilithium_ref_dir}/polyvec.c"
    "${dilithium_ref_dir}/poly.c"
    "${dilithium_ref_dir}/ntt.c"
    "${dilithium_ref_dir}/reduce.c"
    "${dilithium_ref_dir}/rounding.c"
    "${dilithium_ref_dir}/symmetric-shake.c"
)
target_include_directories(
    dilithium_dilithium2_ref
    PUBLIC "${dilithium_ref_dir}"
)
# Every consumer that includes params.h must see the same mode, so that
# CRYPTO_PUBLICKEYBYTES and CRYPTO_SECRETKEYBYTES match the library's sizes.
# ref/config.h defines DILITHIUM_RANDOMIZED_SIGNING itself, so it is not
# passed here: a second definition is an error under -Werror.
target_compile_definitions(dilithium_dilithium2_ref PUBLIC DILITHIUM_MODE=2)
target_link_libraries(dilithium_dilithium2_ref PUBLIC dilithium_fips202_ref)

# ML-DSA-65: the same pinned sources compiled a second time with the mode 3
# parameters, and xrpld's own C for that mode (key generation from a seed and
# the public key of a secret key, which need the mode's internal headers).
# The reference code prefixes every name with its mode
# (pqcrystals_dilithium3_ref_*), so the two sets of objects link together.
# The definition is PRIVATE: no consumer gets a DILITHIUM_MODE from this
# target, and libxrpl reaches it only through the functions of
# include/xrpl/protocol/detail/mldsa65.h, which needs no mode.
add_library(
    dilithium_dilithium3_ref
    OBJECT
    "${dilithium_ref_dir}/sign.c"
    "${dilithium_ref_dir}/packing.c"
    "${dilithium_ref_dir}/polyvec.c"
    "${dilithium_ref_dir}/poly.c"
    "${dilithium_ref_dir}/ntt.c"
    "${dilithium_ref_dir}/reduce.c"
    "${dilithium_ref_dir}/rounding.c"
    "${dilithium_ref_dir}/symmetric-shake.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/libxrpl/protocol/detail/mldsa65_keys.c"
)
target_include_directories(
    dilithium_dilithium3_ref
    PRIVATE "${dilithium_ref_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_definitions(dilithium_dilithium3_ref PRIVATE DILITHIUM_MODE=3)
target_link_libraries(
    dilithium_dilithium3_ref
    PRIVATE dilithium_fips202_ref OpenSSL::Crypto
)
set_target_properties(
    dilithium_fips202_ref
    dilithium_dilithium2_ref
    dilithium_dilithium3_ref
    PROPERTIES UNITY_BUILD OFF
)

# randombytes.c is not compiled, so the library has no randombytes definition.
# The only one at link time is the extern "C" randombytes in
# src/libxrpl/protocol/SecretKey.cpp, which draws from xrpl::cryptoPrng()
# rather than reading /dev/urandom directly.

add_library(dilithium::dilithium2_ref ALIAS dilithium_dilithium2_ref)
add_library(dilithium::libfips202_ref ALIAS dilithium_fips202_ref)
add_library(NIH::dilithium2_ref ALIAS dilithium_dilithium2_ref)

# Link order matters: libraries that provide symbols come after the libraries
# that use them.
target_link_libraries(
    xrpl_libs
    INTERFACE dilithium::dilithium2_ref dilithium::libfips202_ref
)
