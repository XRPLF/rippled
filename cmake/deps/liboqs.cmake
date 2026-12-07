include(FetchContent)

# Falcon-512 (FN-DSA) and SLH-DSA-SHA2-128s (FIPS 205) from liboqs. Pin to an explicit commit, not a moving
# branch ref. Bumping this SHA is a supply-chain decision that must be
# reviewed. 5a1a854 is the liboqs 0.16.0 release tag.
#   https://github.com/open-quantum-safe/liboqs/commit/5a1a854b0dc9f2141bdc771c555ee60c37950183
#
# Only the sources are fetched (SOURCE_SUBDIR names a directory that does not
# exist, so the liboqs CMake project is not added). CMake compiles the
# portable Falcon-padded-512 code and the slhdsa-c SHA2 code below.
FetchContent_Declare(
    liboqs_src
    GIT_REPOSITORY https://github.com/open-quantum-safe/liboqs.git
    GIT_TAG 5a1a854b0dc9f2141bdc771c555ee60c37950183
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(liboqs_src)

# The fetched code keeps its own style. clang-tidy takes the nearest
# .clang-tidy, so this one keeps xrpld's checks off the fetched sources.
file(WRITE "${liboqs_src_SOURCE_DIR}/.clang-tidy" "Checks: '-*'\n")

set(falcon_dir "${liboqs_src_SOURCE_DIR}/src/sig/falcon")
set(falcon_clean_dir "${falcon_dir}/pqclean_falcon-padded-512_clean")
set(falcon_shims_dir "${CMAKE_CURRENT_LIST_DIR}/falcon_shims")

# The "clean" code set only. It emulates floating point with integer
# arithmetic (fpr.h), so key generation and signing give the same bytes on
# every CPU and under every rounding mode, and verification uses no floating
# point at all. The AVX2 and AArch64 sets of liboqs use native floating point
# and are not compiled.
add_library(
    falcon_padded512_clean
    OBJECT
    "${falcon_clean_dir}/codec.c"
    "${falcon_clean_dir}/common.c"
    "${falcon_clean_dir}/fft.c"
    "${falcon_clean_dir}/fpr.c"
    "${falcon_clean_dir}/keygen.c"
    "${falcon_clean_dir}/pqclean.c"
    "${falcon_clean_dir}/rng.c"
    "${falcon_clean_dir}/sign.c"
    "${falcon_clean_dir}/vrfy.c"
)
# The shims come first: fips202.h maps PQClean's SHAKE256 onto OpenSSL and
# randombytes.h maps randombytes onto xrpl_falcon_randombytes. liboqs's own
# pqclean_shims and its generated oqsconfig.h are not used.
target_include_directories(
    falcon_padded512_clean
    SYSTEM
    PRIVATE "${falcon_shims_dir}" "${falcon_clean_dir}"
)
if(MSVC)
    target_compile_options(falcon_padded512_clean PRIVATE /w)
else()
    target_compile_options(falcon_padded512_clean PRIVATE -w)
endif()

# xrpld's own C: the SHAKE256 shim, and the key functions that need
# PQClean's internal header (seeded key generation, public key from a secret).
add_library(
    xrpl_falcon_glue
    OBJECT
    "${falcon_shims_dir}/fips202.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/libxrpl/protocol/detail/falcon_keys.c"
)
target_include_directories(
    xrpl_falcon_glue
    PRIVATE "${falcon_shims_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    xrpl_falcon_glue
    SYSTEM
    PRIVATE "${falcon_clean_dir}"
)

foreach(target falcon_padded512_clean xrpl_falcon_glue)
    target_link_libraries(${target} PRIVATE OpenSSL::Crypto)
    set_target_properties(${target} PROPERTIES UNITY_BUILD OFF)
endforeach()

# Usage requirements only: xrpld code includes
# <pqclean_falcon-padded-512_clean/api.h>. cmake/XrplCore.cmake adds the
# objects of liboqs_object_targets to xrpl.libxrpl, so the installed libxrpl
# carries the PQCLEAN_FALCONPADDED512_CLEAN_* symbols.
add_library(falcon_interface INTERFACE)
target_include_directories(falcon_interface SYSTEM INTERFACE "${falcon_dir}")
target_link_libraries(falcon_interface INTERFACE OpenSSL::Crypto)
add_library(falcon::falcon ALIAS falcon_interface)

# SLH-DSA from slhdsa-c, the SHA2 parameter sets only. slh_sha2.c defines
# every SHA2 set, and its 192 and 256 sets use SHA-512, so sha2_512.c is
# compiled too. The SHAKE sets (slh_shake.c, sha3_*.c), HashSLH-DSA
# (slh_prehash.c) and the liboqs wrappers are not called and not compiled.
# SHA-256 is slhdsa-c's own portable C.
set(slhdsa_dir "${liboqs_src_SOURCE_DIR}/src/sig/slh_dsa")
set(slhdsa_c_dir "${slhdsa_dir}/slh_dsa_c")
set(sphincs_shims_dir "${CMAKE_CURRENT_LIST_DIR}/sphincs_shims")

add_library(
    slhdsa_sha2_c
    OBJECT
    "${slhdsa_c_dir}/slh_dsa.c"
    "${slhdsa_c_dir}/slh_sha2.c"
    "${slhdsa_c_dir}/sha2_256.c"
    "${slhdsa_c_dir}/sha2_512.c"
)
# The shim's oqs/oqs.h defines OQS_API, the only liboqs name the compiled
# sources use.
target_include_directories(
    slhdsa_sha2_c
    SYSTEM
    PRIVATE "${sphincs_shims_dir}" "${slhdsa_c_dir}"
)
if(MSVC)
    target_compile_options(slhdsa_sha2_c PRIVATE /w)
else()
    target_compile_options(slhdsa_sha2_c PRIVATE -w)
endif()
set_target_properties(slhdsa_sha2_c PROPERTIES UNITY_BUILD OFF)

# Usage requirements only: xrpld code includes <slh_dsa_c/slh_dsa.h>, which
# includes <oqs/oqs.h> from the shim.
add_library(sphincs_interface INTERFACE)
target_include_directories(
    sphincs_interface
    SYSTEM
    INTERFACE "${slhdsa_dir}" "${sphincs_shims_dir}"
)
add_library(sphincs::sphincs ALIAS sphincs_interface)

set(liboqs_object_targets falcon_padded512_clean xrpl_falcon_glue slhdsa_sha2_c)
