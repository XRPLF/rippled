#pragma once

#include <xrpl/basics/Slice.h>

#include <secp256k1.h>

#include <optional>

namespace xrpl {

template <class = void>
secp256k1_context const*
secp256k1Context()
{
    struct Holder
    {
        secp256k1_context* impl;
        // SECP256K1_CONTEXT_SIGN and SECP256K1_CONTEXT_VERIFY were deprecated.
        // All contexts support both signing and verification, so
        // SECP256K1_CONTEXT_NONE is the correct flag to use.
        Holder() : impl(secp256k1_context_create(SECP256K1_CONTEXT_NONE))
        {
        }

        ~Holder()
        {
            secp256k1_context_destroy(impl);
        }
    };
    static Holder const kH;
    return kH.impl;
}

enum class ECDSACanonicality { Canonical, FullyCanonical };

/**
 * Determines the canonicality of a signature.
 *
 * A canonical signature is in its most reduced form.
 * For example the R and S components do not contain
 * additional leading zeroes. However, even in
 * canonical form, (R,S) and (R,G-S) are both
 * valid signatures for message M.
 *
 * Therefore, to prevent malleability attacks we
 * define a fully canonical signature as one where:
 *
 *     R < G - S
 *
 * where G is the curve order.
 *
 * This routine returns std::nullopt if the format
 * of the signature is invalid (for example, the
 * points are encoded incorrectly).
 *
 * @return std::nullopt if the signature fails
 *         validity checks.
 *
 * @note Only the format of the signature is checked,
 *       no verification cryptography is performed.
 */
std::optional<ECDSACanonicality>
ecdsaCanonicality(Slice const& sig);

}  // namespace xrpl
