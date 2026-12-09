#pragma once

#include <string_view>

/**
 * Test vectors of the lattice confidential wrapper, base64. Each is one
 * honest statement and proof of the Lether port's fixed-coins proof sets
 * (proof-000.bin of each relation), written by xrpld/gen-vectors.py of the
 * port in the byte form of xrpl::lattice: a polynomial is kPolyBytes bytes, a
 * key kPublicKeyBytes, a ciphertext kCiphertextBytes, an encryption c then
 * its parts. The context hash of every proof is the bytes 0xC2 ^ i.
 */
namespace xrpl::test {

/**
 * Sender, destination and issuer keys; the sender's spending; the Send's
 * encryption with 3 parts; the proof.
 */
extern std::string_view const kSendVector;

/**
 * Holder and issuer keys; the balance (spending plus inbox); the refresh's
 * encryption with 2 parts; the proof.
 */
extern std::string_view const kRefreshVector;

/**
 * Holder key; the spending; the amount, 4 bytes little-endian; the proof.
 */
extern std::string_view const kConvertBackVector;

/**
 * Issuer key; the mirror; the message, one polynomial; the proof.
 */
extern std::string_view const kClawbackVector;

/**
 * The key; the proof.
 */
extern std::string_view const kRegisterVector;

/**
 * A key A^T s + e whose error e is binary except one coefficient of 2; a
 * proof of the register relation before C2.4 (an approximate range proof on
 * the key error), which the exact relation refuses.
 */
extern std::string_view const kRegisterSmallKeyErrorVector;

/**
 * A key A^T s + e whose error is 120 or -120 on every coefficient; a proof
 * of the register relation before C2.4, which the exact relation refuses.
 */
extern std::string_view const kRegisterLargeKeyErrorVector;

}  // namespace xrpl::test
