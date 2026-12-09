#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/**
 * Lattice confidential amounts: the ciphertext arithmetic and the proof
 * checks of the confidential MPT flows on Module-LWE and Module-SIS, from the
 * lether package (a port of the Lether artifact, eprint 2026/076).
 *
 * The ring is R_q = Z_q[x]/(x^64 + 1). A public key is b = A^T s + e with s
 * and e binary; an encryption of a message m to keys b_1..b_N is one
 * c = A r + e_u and one part v_i = <b_i, r> + y_i + DELTA m per key, where
 * DELTA = round(q / (2t + 2)) and A is a protocol constant. The ciphertext a
 * key holds is (c, v_i), and ciphertexts add. A sum of at most t fresh
 * ciphertexts decrypts. A message holds an amount in its first 32
 * coefficients, one bit each; a balance message has t added to every
 * coefficient, a transfer message has not.
 *
 * Each verify runs on a thread of its own with an 8 MiB stack, because the
 * library keeps up to about 2 MiB of working values on the stack; the caller
 * waits for it. Calls of one relation wait for each other; calls of
 * different relations run at the same time.
 */
namespace xrpl::lattice {

/**
 * Coefficients of a polynomial.
 */
inline constexpr std::size_t kDegree = 64;

/**
 * The modulus q.
 */
inline constexpr std::uint64_t kModulus = 8'796'093'022'933;

/**
 * Bits of a coefficient in its byte form: q is just above 2^43.
 */
inline constexpr std::size_t kCoefficientBits = 44;

/**
 * Polynomials in a secret key and in the c (or u) of a ciphertext.
 */
inline constexpr std::size_t kKeyRank = 28;

/**
 * Polynomials in a public key and in the randomness r.
 */
inline constexpr std::size_t kRandomnessRank = 25;

/**
 * The largest number of fresh ciphertexts whose sum decrypts (t).
 */
inline constexpr std::uint32_t kMaxAdds = 23;

/**
 * Bits of a confidential amount.
 */
inline constexpr std::size_t kAmountBits = 32;

/**
 * Parts of a Send (sender, destination, issuer).
 */
inline constexpr std::size_t kSendParts = 3;

/**
 * Parts of a refresh and of a Convert (holder, issuer).
 */
inline constexpr std::size_t kRefreshParts = 2;
inline constexpr std::size_t kConvertParts = 2;

/**
 * Bytes of one polynomial.
 */
inline constexpr std::size_t kPolyBytes = kDegree * kCoefficientBits / 8;

/**
 * Bytes of a public key.
 */
inline constexpr std::size_t kPublicKeyBytes = kRandomnessRank * kPolyBytes;

/**
 * Bytes of a ciphertext (u, v).
 */
inline constexpr std::size_t kCiphertextBytes = (kKeyRank + 1) * kPolyBytes;

/**
 * The largest proof a verifier reads.
 */
inline constexpr std::size_t kMaxProofBytes = 49'152;

/**
 * Convert: the bound on every coefficient of the revealed r and e_u.
 */
inline constexpr std::int64_t kConvertRandomnessBound = 932'840;

/**
 * Convert: the bound on every coefficient of each revealed y_i.
 */
inline constexpr std::int64_t kConvertNoiseBound = 119'403'585;

/**
 * A polynomial; every coefficient is in [0, q).
 */
using Poly = std::array<std::uint64_t, kDegree>;

/**
 * A public key b.
 */
struct PublicKey
{
    std::array<Poly, kRandomnessRank> b;
};

/**
 * A ciphertext (u, v) that one key decrypts.
 */
struct Ciphertext
{
    std::array<Poly, kKeyRank> u;
    Poly v;
};

/**
 * One encryption to several keys: one c and one part per key.
 */
struct Encryption
{
    std::array<Poly, kKeyRank> c;
    std::vector<Poly> parts;
};

/**
 * The randomness of an encryption: r, e_u and one y per part.
 */
struct Randomness
{
    std::array<Poly, kRandomnessRank> r;
    std::array<Poly, kKeyRank> eu;
    std::vector<Poly> y;
};

/**
 * Read a public key from its byte form.
 *
 * Each polynomial is 64 coefficients of 44 bits, packed little-endian.
 *
 * @param data Exactly kPublicKeyBytes bytes.
 * @return The key, or nothing when the size is wrong or a coefficient is not
 *         below q.
 */
[[nodiscard]] std::optional<PublicKey>
decodePublicKey(Slice data);

/**
 * Read a ciphertext from its byte form, u then v.
 *
 * @param data Exactly kCiphertextBytes bytes.
 * @return The ciphertext, or nothing when the size is wrong or a coefficient
 *         is not below q.
 */
[[nodiscard]] std::optional<Ciphertext>
decodeCiphertext(Slice data);

/**
 * Read an encryption from its byte form, c then each part.
 *
 * @param data Exactly (kKeyRank + parts) * kPolyBytes bytes.
 * @param parts The number of parts.
 * @return The encryption, or nothing when the size is wrong or a coefficient
 *         is not below q.
 */
[[nodiscard]] std::optional<Encryption>
decodeEncryption(Slice data, std::size_t parts);

/**
 * Read randomness from its byte form, r, e_u, then each y.
 *
 * @param data Exactly (kRandomnessRank + kKeyRank + parts) * kPolyBytes
 *        bytes.
 * @param parts The number of parts.
 * @return The randomness, or nothing when the size is wrong or a coefficient
 *         is not below q.
 */
[[nodiscard]] std::optional<Randomness>
decodeRandomness(Slice data, std::size_t parts);

/**
 * Write the byte form that decodePublicKey reads.
 *
 * @param key The key.
 * @return kPublicKeyBytes bytes.
 */
[[nodiscard]] Buffer
encode(PublicKey const& key);

/**
 * Write the byte form that decodeCiphertext reads.
 *
 * @param ciphertext The ciphertext.
 * @return kCiphertextBytes bytes.
 */
[[nodiscard]] Buffer
encode(Ciphertext const& ciphertext);

/**
 * Write the byte form that decodeEncryption reads.
 *
 * @param encryption The encryption.
 * @return (kKeyRank + parts) * kPolyBytes bytes.
 */
[[nodiscard]] Buffer
encode(Encryption const& encryption);

/**
 * The sum of two ciphertexts under one key. The message of the sum is the
 * sum of the messages, and its level is the sum of their levels.
 *
 * @param a A ciphertext.
 * @param b A ciphertext under the same key.
 * @return a + b, coefficient by coefficient, modulo q.
 */
[[nodiscard]] Ciphertext
add(Ciphertext const& a, Ciphertext const& b);

/**
 * The ciphertext that the key of one part decrypts: (c, v_i).
 *
 * @param encryption The encryption.
 * @param part The index of the part, below encryption.parts.size().
 * @return The ciphertext of that part.
 */
[[nodiscard]] Ciphertext
partOf(Encryption const& encryption, std::size_t part);

/**
 * The trivial ciphertext of a zero transfer message, (0, 0). It is the empty
 * inbox; it has no noise, so it adds no level.
 *
 * @return The ciphertext.
 */
[[nodiscard]] Ciphertext
zeroTransfer();

/**
 * The trivial ciphertext of a zero balance message, (0, DELTA t) with t on
 * every coefficient. It is the empty spending balance and the empty issuer
 * mirror; it has no noise, so it adds no level.
 *
 * @return The ciphertext.
 */
[[nodiscard]] Ciphertext
zeroBalance();

/**
 * The transfer message of an amount: its bits in the first 32 coefficients.
 *
 * @param amount The amount.
 * @return The message.
 */
[[nodiscard]] Poly
amountMessage(std::uint32_t amount);

/**
 * Encrypt a message to keys with the given randomness.
 *
 * @param keys The keys, one part each.
 * @param message The message every part carries.
 * @param randomness r, e_u and one y per key.
 * @return The encryption; nothing when the number of y differs from the
 *         number of keys.
 */
[[nodiscard]] std::optional<Encryption>
encrypt(std::span<PublicKey const> keys, Poly const& message, Randomness const& randomness);

/**
 * The encryption of a Convert from its revealed randomness. The amount is
 * public, so a validator computes the ciphertexts itself. Short randomness
 * is required: with large noise in a part, the key of that part could not
 * decrypt its sum or claw it back.
 *
 * @param holder The holder's key (part 0, the inbox).
 * @param issuer The issuer's key (part 1, the mirror).
 * @param amount The amount converted.
 * @param randomness The revealed randomness, with kConvertParts y.
 * @return The encryption of amountMessage(amount) to holder and issuer, or
 *         nothing when the number of y is wrong, a coefficient of r or e_u is
 *         over kConvertRandomnessBound, or one of y over kConvertNoiseBound.
 */
[[nodiscard]] std::optional<Encryption>
recomputeConvert(
    PublicKey const& holder,
    PublicKey const& issuer,
    std::uint32_t amount,
    Randomness const& randomness);

/**
 * Check the proof of a Send: the parts encrypt -m, m and m to sender,
 * destination and issuer with one randomness, and the sender's spending plus
 * its part decrypts, under the secret of the sender's key, to a balance of
 * 32 bits.
 *
 * @param proof The proof.
 * @param context The hash that binds the proof to its transaction.
 * @param sender The sender's key.
 * @param destination The destination's key.
 * @param issuer The issuer's key.
 * @param spending The sender's spending balance before the Send.
 * @param send The Send's encryption, with kSendParts parts.
 * @return true when the proof holds.
 */
[[nodiscard]] bool
verifySend(
    Slice proof,
    uint256 const& context,
    PublicKey const& sender,
    PublicKey const& destination,
    PublicKey const& issuer,
    Ciphertext const& spending,
    Encryption const& send);

/**
 * Check the proof of a refresh: the balance decrypts, under the secret of
 * the holder's key, to a balance of 32 bits, and the refresh encrypts that
 * balance as a balance message to holder and issuer.
 *
 * @param proof The proof.
 * @param context The hash that binds the proof to its transaction.
 * @param holder The holder's key.
 * @param issuer The issuer's key.
 * @param balance The holder's spending plus inbox.
 * @param refresh The new encryption, with kRefreshParts parts.
 * @return true when the proof holds.
 */
[[nodiscard]] bool
verifyRefresh(
    Slice proof,
    uint256 const& context,
    PublicKey const& holder,
    PublicKey const& issuer,
    Ciphertext const& balance,
    Encryption const& refresh);

/**
 * Check the proof of a ConvertBack: the spending less the amount decrypts,
 * under the secret of the holder's key, to a balance of 32 bits.
 *
 * @param proof The proof.
 * @param context The hash that binds the proof to its transaction.
 * @param holder The holder's key.
 * @param spending The holder's spending balance.
 * @param amount The amount converted back.
 * @return true when the proof holds.
 */
[[nodiscard]] bool
verifyConvertBack(
    Slice proof,
    uint256 const& context,
    PublicKey const& holder,
    Ciphertext const& spending,
    std::uint32_t amount);

/**
 * Check the proof of a Clawback: the mirror decrypts to the message under
 * the secret of the issuer's key.
 *
 * @param proof The proof.
 * @param context The hash that binds the proof to its transaction.
 * @param issuer The issuer's key.
 * @param mirror The issuer's mirror of the holder's balance.
 * @param message The message the mirror decrypts to.
 * @return true when the proof holds.
 */
[[nodiscard]] bool
verifyClawback(
    Slice proof,
    uint256 const& context,
    PublicKey const& issuer,
    Ciphertext const& mirror,
    Poly const& message);

/**
 * Check the proof of a key registration: the key is A^T s + e with s and e
 * binary, so its owner knows a secret that decrypts.
 *
 * @param proof The proof.
 * @param context The hash that binds the proof to its transaction.
 * @param key The key.
 * @return true when the proof holds.
 */
[[nodiscard]] bool
verifyRegister(Slice proof, uint256 const& context, PublicKey const& key);

}  // namespace xrpl::lattice
