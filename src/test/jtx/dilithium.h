#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/detail/DilithiumAlgorithm.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace xrpl::test::jtx {

/**
 * A copy of a Dilithium secret key whose tr no longer matches its public key: byte 64, the first
 * byte of tr in the FIPS 204 skEncode layout rho || K || tr || ..., is flipped.
 *
 * @param sk A 2560-byte Dilithium secret key.
 * @return The changed copy.
 */
inline SecretKey
withChangedTr(SecretKey const& sk)
{
    std::array<std::uint8_t, xrpl::detail::kDilithiumSecretKeySize> bytes{};
    std::copy(sk.data(), sk.data() + sk.size(), bytes.begin());
    bytes[64] ^= 0x01;
    return SecretKey(Slice{bytes.data(), bytes.size()});
}

}  // namespace xrpl::test::jtx
