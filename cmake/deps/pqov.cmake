include(FetchContent)

# Pin to an explicit commit, not a moving branch ref. Bumping this SHA is a
# supply-chain decision that must be reviewed; never revert to a branch tag
# here. fac2ec1 is the pqov round 3 code whose OV-Ip pkc sizes and known-answer
# digest the UOV specification uses.
#   https://github.com/pqov/pqov/commit/fac2ec1fe6d8ea508eab4b98eb5341e1eed930a4
#
# Only the sources are fetched (SOURCE_SUBDIR names a directory that does not
# exist). pqov has no CMake build; the objects are compiled below.
FetchContent_Declare(
    pqov_src
    GIT_REPOSITORY https://github.com/pqov/pqov.git
    GIT_TAG fac2ec1fe6d8ea508eab4b98eb5341e1eed930a4
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(pqov_src)

# The reference code keeps its own style. clang-tidy takes the nearest
# .clang-tidy, so this one keeps xrpld's checks off the fetched sources, which
# CI's full clang-tidy run would otherwise reach through compile_commands.json.
file(WRITE "${pqov_src_SOURCE_DIR}/.clang-tidy" "Checks: '-*'\n")

set(pqov_dir "${pqov_src_SOURCE_DIR}")

# OV-Ip (GF(256), 119 variables, 45 equations) with compressed public keys:
# the parameter set and variant of the pqov Makefile's PARAM=3 VARIANT=2.
set(pqov_definitions _OV256_119_45 _OV_PKC)

# The code every variant compiles, with the variant's definitions. pqov's
# headers rename each of these functions with PQOV_NAMESPACE, which puts the
# parameter set, the variant and the implementation in the name (for example
# pqov_uov_Ip_pkc_ref_ov_sign), so the variants link side by side.
# utils_hash.c and utils_randombytes.c take SHAKE256 and randombytes() from
# OpenSSL, the default of pqov's src/config.h; xrpld already links OpenSSL.
# fips202.c is not compiled: it is used only when no utils option is set,
# which src/config.h does not allow.
set(pqov_core_sources
    "${pqov_dir}/src/blas_matrix.c"
    "${pqov_dir}/src/ov.c"
    "${pqov_dir}/src/ov_keypair.c"
    "${pqov_dir}/src/ov_keypair_computation.c"
    "${pqov_dir}/src/ov_publicmap.c"
    "${pqov_dir}/src/parallel_matrix_op.c"
    "${pqov_dir}/utils/utils_hash.c"
    "${pqov_dir}/utils/utils_prng.c"
    "${pqov_dir}/utils/utils_randombytes.c"
)

# The portable AES-128 of utils_prng.c. Its functions carry no
# PQOV_NAMESPACE, so it is compiled once and shared by the variants that use
# it, instead of once per variant.
add_library(pqov_aes_ffs OBJECT "${pqov_dir}/utils/aes128_4r_ffs.c")
target_include_directories(pqov_aes_ffs PRIVATE "${pqov_dir}/utils")

set(pqov_object_targets pqov_aes_ffs)
set(pqov_variant_definitions)

# Portable C: every platform, and the only variant on Windows.
add_library(
    pqov_ref
    OBJECT
    ${pqov_core_sources}
    "${pqov_dir}/src/ref/blas_matrix_ref.c"
)
target_include_directories(
    pqov_ref
    PRIVATE "${pqov_dir}/src" "${pqov_dir}/utils" "${pqov_dir}/src/ref"
)
target_compile_definitions(pqov_ref PRIVATE ${pqov_definitions})
list(APPEND pqov_object_targets pqov_ref)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$" AND NOT MSVC)
    # NEON is part of every AArch64 CPU, so this variant needs no check at
    # run time. AES comes from the AES instructions on Apple silicon, and from
    # pqov's bit-sliced NEON AES elsewhere, as the pqov Makefile chooses.
    set(pqov_neon_sources
        ${pqov_core_sources}
        "${pqov_dir}/src/neon/blas_matrix_neon.c"
        "${pqov_dir}/src/neon/gf16_tabs_neon.c"
    )
    set(pqov_neon_includes
        "${pqov_dir}/src"
        "${pqov_dir}/utils"
        "${pqov_dir}/src/ref"
        "${pqov_dir}/src/amd64"
        "${pqov_dir}/src/neon"
    )
    if(APPLE)
        list(
            APPEND pqov_neon_sources
            "${pqov_dir}/utils/neon_aesinst/aes_neonaes.c"
        )
        list(APPEND pqov_neon_includes "${pqov_dir}/utils/neon_aesinst")
        set(pqov_neon_definitions _BLAS_NEON_ _APPLE_SILICON_)
        set(pqov_neon_options -march=armv8-a+crypto+aes)
    else()
        list(
            APPEND pqov_neon_sources
            "${pqov_dir}/utils/neon_aesffs/neon_aesffs.c"
        )
        list(APPEND pqov_neon_includes "${pqov_dir}/utils/neon_aesffs")
        set(pqov_neon_definitions _BLAS_NEON_)
        set(pqov_neon_options -march=armv8-a)
    endif()
    add_library(pqov_neon OBJECT ${pqov_neon_sources})
    target_include_directories(pqov_neon PRIVATE ${pqov_neon_includes})
    target_compile_definitions(
        pqov_neon
        PRIVATE ${pqov_definitions} ${pqov_neon_definitions}
    )
    target_compile_options(
        pqov_neon
        PRIVATE ${pqov_neon_options} -flax-vector-conversions
    )
    list(APPEND pqov_object_targets pqov_neon)
    list(APPEND pqov_variant_definitions PQOV_HAVE_NEON=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND NOT MSVC)
    # AVX2 and AES-NI. src/libxrpl/protocol/detail/UOVAlgorithm.cpp uses this
    # variant only on a CPU that reports AVX2 and AES at run time.
    add_library(
        pqov_avx2
        OBJECT
        ${pqov_core_sources}
        "${pqov_dir}/src/avx2/blas_matrix_avx2.c"
        "${pqov_dir}/src/avx2/gf256_tabs.c"
        "${pqov_dir}/src/ssse3/gf16_tabs.c"
        "${pqov_dir}/utils/x86aesni/x86aesni.c"
    )
    target_include_directories(
        pqov_avx2
        PRIVATE
            "${pqov_dir}/src"
            "${pqov_dir}/utils"
            "${pqov_dir}/src/ref"
            "${pqov_dir}/src/amd64"
            "${pqov_dir}/src/ssse3"
            "${pqov_dir}/src/avx2"
            "${pqov_dir}/utils/x86aesni"
    )
    target_compile_definitions(
        pqov_avx2
        PRIVATE ${pqov_definitions} _BLAS_AVX2_ _MUL_WITH_MULTAB_
    )
    target_compile_options(pqov_avx2 PRIVATE -mavx2 -maes)
    list(APPEND pqov_object_targets pqov_avx2)
    list(APPEND pqov_variant_definitions PQOV_HAVE_AVX2=1)
endif()

foreach(target IN LISTS pqov_object_targets)
    target_link_libraries(${target} PRIVATE OpenSSL::Crypto)
    set_target_properties(${target} PROPERTIES UNITY_BUILD OFF)
endforeach()

# Usage requirements only: which variants exist. cmake/XrplCore.cmake adds
# the objects of pqov_object_targets to xrpl.libxrpl, so the installed
# libxrpl carries the pqov_uov_Ip_pkc_* symbols.
add_library(pqov_interface INTERFACE)
target_compile_definitions(pqov_interface INTERFACE ${pqov_variant_definitions})
target_link_libraries(pqov_interface INTERFACE OpenSSL::Crypto)
add_library(pqov::pqov ALIAS pqov_interface)
