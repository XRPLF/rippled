#pragma once

#include <string_view>

/**
 * Test vectors of the ConfidentialTransferLattice suite, base64. Each is the
 * register context of one transaction of testKeyErrorRefused (32 bytes), a
 * key A^T s + e with a large error (xrpl::lattice::kPublicKeyBytes bytes) and a
 * proof of the register relation before C2.4 for that context. The verifier
 * of that relation accepts each proof; the exact relation refuses it.
 * Small: e is binary except one coefficient of 2. Large: e is 120 or -120 on
 * every coefficient.
 */
namespace xrpl::test {

/**
 * The first MPTokenIssuanceSet of alice, with the small key.
 */
extern std::string_view const kIssuerSmallKeyErrorVector;

/**
 * The second MPTokenIssuanceSet of alice, with the large key.
 */
extern std::string_view const kIssuerLargeKeyErrorVector;

/**
 * The first ConfidentialMPTConvert of bob, with the small key.
 */
extern std::string_view const kHolderSmallKeyErrorVector;

/**
 * The second ConfidentialMPTConvert of bob, with the large key.
 */
extern std::string_view const kHolderLargeKeyErrorVector;

}  // namespace xrpl::test
