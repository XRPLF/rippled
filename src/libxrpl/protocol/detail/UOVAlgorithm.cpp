#include <xrpl/protocol/detail/UOVAlgorithm.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/detail/pqov.h>

#include <cstddef>
#include <cstdint>

namespace xrpl::detail {

namespace {

// One pqov implementation. Every implementation computes the same functions;
// only the speed differs.
struct Implementation
{
    char const* name;
    int (*keypair)(std::uint8_t*, std::uint8_t*, std::uint8_t const*);
    int (*expandSk)(std::uint8_t*, std::uint8_t const*);
    int (*sign)(std::uint8_t*, std::uint8_t const*, std::uint8_t const*, std::size_t);
    int (*expandPk)(std::uint8_t*, std::uint8_t const*);
    int (*verify)(std::uint8_t const*, std::size_t, std::uint8_t const*, std::uint8_t const*);
};

Implementation
chooseImplementation() noexcept
{
#if PQOV_HAVE_AVX2
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("aes"))
    {
        return {
            .name = "avx2",
            .keypair = pqov_uov_Ip_pkc_avx2_generate_keypair_pkc,
            .expandSk = pqov_uov_Ip_pkc_avx2_expand_sk,
            .sign = pqov_uov_Ip_pkc_avx2_ov_sign,
            .expandPk = pqov_uov_Ip_pkc_avx2_expand_pk,
            .verify = pqov_uov_Ip_pkc_avx2_ov_verify,
        };
    }
#endif
#if PQOV_HAVE_NEON
    // Every AArch64 CPU has NEON.
    return {
        .name = "neon",
        .keypair = pqov_uov_Ip_pkc_neon_generate_keypair_pkc,
        .expandSk = pqov_uov_Ip_pkc_neon_expand_sk,
        .sign = pqov_uov_Ip_pkc_neon_ov_sign,
        .expandPk = pqov_uov_Ip_pkc_neon_expand_pk,
        .verify = pqov_uov_Ip_pkc_neon_ov_verify,
    };
#else
    return {
        .name = "portable",
        .keypair = pqov_uov_Ip_pkc_ref_generate_keypair_pkc,
        .expandSk = pqov_uov_Ip_pkc_ref_expand_sk,
        .sign = pqov_uov_Ip_pkc_ref_ov_sign,
        .expandPk = pqov_uov_Ip_pkc_ref_expand_pk,
        .verify = pqov_uov_Ip_pkc_ref_ov_verify,
    };  // LCOV_EXCL_LINE runs only on an x86-64 CPU without AVX2 or AES
#endif
}

Implementation const&
implementation() noexcept
{
    static Implementation const kChosen = chooseImplementation();
    return kChosen;
}

}  // namespace

bool
uovKeypairFromSeed(std::uint8_t* cpk, std::uint8_t* sk, std::uint8_t const* seed) noexcept
{
    return implementation().keypair(cpk, sk, seed) == 0;
}

bool
uovExpandSecretKey(std::uint8_t* sk, std::uint8_t const* seed) noexcept
{
    return implementation().expandSk(sk, seed) == 0;
}

bool
uovSign(std::uint8_t* sig, std::uint8_t const* sk, Slice const& msg) noexcept
{
    return implementation().sign(sig, sk, msg.data(), msg.size()) == 0;
}

bool
uovExpandPublicKey(std::uint8_t* pk, std::uint8_t const* cpk) noexcept
{
    return implementation().expandPk(pk, cpk) == 0;
}

bool
uovVerify(std::uint8_t const* pk, Slice const& msg, std::uint8_t const* sig) noexcept
{
    return implementation().verify(msg.data(), msg.size(), sig, pk) == 0;
}

char const*
uovImplementationName() noexcept
{
    return implementation().name;
}

namespace {

// A validator reference names a UovIp key, the only uov type; `sk` holds its
// 32 byte seed.

Buffer
signDigest(SecretKey const& sk, UInt256 const& digest)
{
    auto const sig = uov::sign(
        uov::ParameterSet::UovIp, Slice(sk.data(), sk.size()), Slice(digest.data(), digest.size()));
    if (!sig)
        logicError("signDigest: uov signing failed");  // LCOV_EXCL_LINE pqov failure
    return Buffer{sig->data(), sig->size()};
}

Buffer
signMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    auto const sig = uov::sign(uov::ParameterSet::UovIp, Slice(sk.data(), sk.size()), m);
    if (!sig)
        logicError("sign: uov signing failed");  // LCOV_EXCL_LINE pqov failure
    return Buffer{sig->data(), sig->size()};
}

}  // namespace

// A validator reference is the hash of a key form. It verifies no signature:
// uov::verify() takes the key form.
constinit KeyOperations const kUOVOperations{
    .signDigest = &signDigest,
    .verifyDigest = nullptr,
    .signMessage = &signMessage,
    .verifyMessage = nullptr,
    .derivePublic = nullptr,
};

}  // namespace xrpl::detail
