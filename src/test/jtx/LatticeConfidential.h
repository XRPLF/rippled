#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/LatticeConfidential.h>

#include <cstdint>
#include <vector>

/**
 * A prover and a decryption for the lattice confidential MPT transactions,
 * for tests only. Proofs come from the lether package's own provers
 * (lether_<relation>_prove); this file builds their witnesses from a
 * secret key, as the port's c2-rel-data.sage and c2-send-data.sage do.
 * Every random value comes from the seed it is given, so a test makes the
 * same proof each time.
 */
namespace xrpl::test::jtx::lether {

/**
 * A secret (s, e), both binary, and its public key A^T s + e.
 */
struct Secret
{
    std::vector<std::int64_t> s;
    std::vector<std::int64_t> e;
    lattice::PublicKey key;
    Buffer keyBytes;
};

/**
 * A new secret from a seed.
 *
 * @param seed The seed.
 * @param errorCoefficient When not 0 or 1, the first coefficient of e takes
 *        this value, which makes a key that no register proof holds for.
 * @return The secret and its key.
 */
[[nodiscard]] Secret
makeSecret(std::uint64_t seed, std::int64_t errorCoefficient = 0);

/**
 * The message a ciphertext decrypts to under a secret: each coefficient in
 * [0, 2t + 2).
 */
[[nodiscard]] std::vector<std::int64_t>
decrypt(Secret const& secret, lattice::Ciphertext const& ciphertext);

/**
 * The value of a balance message: the sum over j < 32 of 2^j (m_j - t).
 */
[[nodiscard]] std::int64_t
balanceValue(Secret const& secret, lattice::Ciphertext const& ciphertext);

/**
 * The value of a transfer message: the sum over j < 32 of 2^j m_j.
 */
[[nodiscard]] std::int64_t
transferValue(Secret const& secret, lattice::Ciphertext const& ciphertext);

/**
 * A register proof of the secret's key.
 */
[[nodiscard]] Buffer
proveRegister(Secret const& secret, uint256 const& context);

/**
 * The fields of a Send: sfSenderEncryptedAmount (c and the sender's part),
 * sfDestinationEncryptedAmount, sfIssuerEncryptedAmount and sfZKProof.
 */
struct SendFields
{
    Buffer sender;
    Buffer destination;
    Buffer issuer;
    Buffer proof;
};

/**
 * A Send of an amount: its encryption to the three keys and its proof.
 *
 * @param sender The sender's secret.
 * @param spending The sender's spending balance on the ledger.
 * @param destination The destination's key.
 * @param issuer The issuer's key.
 * @param amount The amount sent; at most the spending's value.
 * @param context The context hash of the transaction.
 * @param seed The seed of the encryption randomness and the proof coins.
 */
[[nodiscard]] SendFields
proveSend(
    Secret const& sender,
    lattice::Ciphertext const& spending,
    lattice::PublicKey const& destination,
    lattice::PublicKey const& issuer,
    std::uint32_t amount,
    uint256 const& context,
    std::uint64_t seed);

/**
 * The fields of a MergeInbox with a refresh: sfHolderEncryptedAmount (c and
 * the holder's part), sfIssuerEncryptedAmount and sfZKProof.
 */
struct RefreshFields
{
    Buffer holder;
    Buffer issuer;
    Buffer proof;
};

/**
 * A refresh of the holder's spending plus inbox to the holder and the
 * issuer.
 */
[[nodiscard]] RefreshFields
proveRefresh(
    Secret const& holder,
    lattice::Ciphertext const& balance,
    lattice::PublicKey const& issuer,
    uint256 const& context,
    std::uint64_t seed);

/**
 * The fields of a ConfidentialMPTMigrate, sfHolderEncryptedAmount (c and the
 * holder's part) and sfIssuerEncryptedAmount, and the randomness of the
 * encryption, which the program of the receipt takes as secret input: r
 * (25 polynomials), e_u (28) and y (2), one signed byte a coefficient.
 */
struct BalanceEncryption
{
    Buffer holder;
    Buffer issuer;
    Buffer r;
    Buffer eu;
    Buffer y;
};

/**
 * A fresh encryption of the balance message of an amount to the holder and
 * the issuer, with each random coefficient -1, 0 or 1.
 *
 * @param holder The holder's key.
 * @param issuer The issuer's key.
 * @param amount The amount.
 * @param seed The seed of the randomness.
 */
[[nodiscard]] BalanceEncryption
encryptBalance(
    lattice::PublicKey const& holder,
    lattice::PublicKey const& issuer,
    std::uint32_t amount,
    std::uint64_t seed);

/**
 * A ConvertBack proof of an amount from the spending.
 */
[[nodiscard]] Buffer
proveConvertBack(
    Secret const& holder,
    lattice::Ciphertext const& spending,
    std::uint32_t amount,
    uint256 const& context,
    std::uint64_t seed);

/**
 * A Clawback's sfZKProof: the proof that the mirror decrypts to its
 * message under the issuer's secret, then the 64 message bytes.
 */
[[nodiscard]] Buffer
proveClawback(
    Secret const& issuer,
    lattice::Ciphertext const& mirror,
    uint256 const& context,
    std::uint64_t seed);

}  // namespace xrpl::test::jtx::lether
