#pragma once

#include <cstddef>
#include <cstdint>

// The pqov functions that src/libxrpl/protocol/detail/UOVAlgorithm.cpp calls,
// from the objects cmake/deps/pqov.cmake compiles into libxrpl. pqov's
// PQOV_NAMESPACE names each one
// pqov_uov_Ip_pkc_<implementation>_<function>. The byte
// arguments are pqov's packed structures: the compressed public key (cpk_t,
// 46,591 bytes), the expanded public key (pk_t, 321,300 bytes), the secret key
// (sk_t, 278,087 bytes), the 32 byte secret seed and the 135 byte signature.
// Each function returns 0 on success.
extern "C" {
int
pqov_uov_Ip_pkc_ref_generate_keypair_pkc(
    std::uint8_t* cpk,
    std::uint8_t* sk,
    std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_ref_expand_sk(std::uint8_t* sk, std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_ref_ov_sign(
    std::uint8_t* sig,
    std::uint8_t const* sk,
    std::uint8_t const* msg,
    std::size_t msgSize);
int
pqov_uov_Ip_pkc_ref_expand_pk(std::uint8_t* pk, std::uint8_t const* cpk);
int
pqov_uov_Ip_pkc_ref_ov_verify(
    std::uint8_t const* msg,
    std::size_t msgSize,
    std::uint8_t const* sig,
    std::uint8_t const* pk);

#if PQOV_HAVE_NEON
int
pqov_uov_Ip_pkc_neon_generate_keypair_pkc(
    std::uint8_t* cpk,
    std::uint8_t* sk,
    std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_neon_expand_sk(std::uint8_t* sk, std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_neon_ov_sign(
    std::uint8_t* sig,
    std::uint8_t const* sk,
    std::uint8_t const* msg,
    std::size_t msgSize);
int
pqov_uov_Ip_pkc_neon_expand_pk(std::uint8_t* pk, std::uint8_t const* cpk);
int
pqov_uov_Ip_pkc_neon_ov_verify(
    std::uint8_t const* msg,
    std::size_t msgSize,
    std::uint8_t const* sig,
    std::uint8_t const* pk);
#endif

#if PQOV_HAVE_AVX2
int
pqov_uov_Ip_pkc_avx2_generate_keypair_pkc(
    std::uint8_t* cpk,
    std::uint8_t* sk,
    std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_avx2_expand_sk(std::uint8_t* sk, std::uint8_t const* skSeed);
int
pqov_uov_Ip_pkc_avx2_ov_sign(
    std::uint8_t* sig,
    std::uint8_t const* sk,
    std::uint8_t const* msg,
    std::size_t msgSize);
int
pqov_uov_Ip_pkc_avx2_expand_pk(std::uint8_t* pk, std::uint8_t const* cpk);
int
pqov_uov_Ip_pkc_avx2_ov_verify(
    std::uint8_t const* msg,
    std::size_t msgSize,
    std::uint8_t const* sig,
    std::uint8_t const* pk);
#endif
}
