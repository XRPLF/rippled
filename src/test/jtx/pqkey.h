#pragma once

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/fee.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/SField.h>

#include <optional>
#include <vector>

/**
 * PQKeySet transactions and signatures by the account reference of a
 * Dilithium (ML-DSA-44) key.
 *
 * A key is a jtx::Account made with KeyType::Dilithium: its AccountID is the
 * key id of its key, so its reference names its master key.
 */
namespace xrpl::test::jtx::pqkey {

/**
 * The key form of the key of a Dilithium account.
 *
 * @param key The account; its key type is Dilithium.
 * @return 0xF0, the ML-DSA-44 type byte and the key.
 */
Blob
keyForm(Account const& key);

/**
 * The account reference of the key of a Dilithium account.
 *
 * @param key The account; its key type is Dilithium.
 * @return 0xF1 and the key id.
 */
Blob
reference(Account const& key);

/**
 * A PQKeySet that publishes a key form.
 *
 * @param account The account that sends it.
 * @param keyForm The key form to publish.
 * @return The transaction, with no fee and no signature.
 */
json::Value
set(Account const& account, Blob const& keyForm);

/**
 * A PQKeySet that deletes a published key.
 *
 * @param account The account that sends it.
 * @param keyID The key id of the key to delete.
 * @return The transaction, with no signature.
 */
json::Value
del(Account const& account, AccountID const& keyID);

/**
 * The fee of a PQKeySet that publishes an ML-DSA-44 key: the base fee of the
 * open ledger and one base fee for each 10 of the 1,314 bytes of the key form.
 *
 * @param env The environment.
 * @return The fee.
 */
Fee
setFee(Env const& env);

/**
 * Sign a transaction as a single signer with the account reference of a key
 * as SigningPubKey: as the transaction's signer, or in a role signature field
 * such as SponsorSignature.
 */
class Sig
{
private:
    Account key_;
    SField const* subField_;
    Account signer_;

public:
    explicit Sig(Account key, SField const* subField = nullptr);

    /**
     * Sign with another key under this key's reference: a signature that
     * does not verify with the key.
     *
     * @param signer The account whose key signs.
     * @return The changed funclet.
     */
    [[nodiscard]] Sig
    signedWith(Account signer) const;

    void
    operator()(Env&, JTx& jt) const;
};

/**
 * One signer of a multi-signed transaction: the signer's account and the key
 * that signs, by its account reference or by its full public key.
 */
struct MultiSigner
{
    Account account;
    Account key;
    bool byReference = true;
    /**
     * The account whose key signs in place of `key`: a signature that does
     * not verify with `key`.
     */
    std::optional<Account> signedWith = std::nullopt;
};

/**
 * Multi-sign a transaction with signers by reference or by full key.
 */
class Msig
{
private:
    std::vector<MultiSigner> signers_;

public:
    explicit Msig(std::vector<MultiSigner> signers);

    void
    operator()(Env&, JTx& jt) const;
};

/**
 * Add a BatchSigners entry for `account`, signed by `key` by its account
 * reference.
 */
class BatchSig
{
private:
    Account account_;
    Account key_;
    Account signer_;

public:
    BatchSig(Account account, Account key);

    /**
     * Sign with another key under this key's reference: a signature that
     * does not verify with the key.
     *
     * @param signer The account whose key signs.
     * @return The changed funclet.
     */
    [[nodiscard]] BatchSig
    signedWith(Account signer) const;

    void
    operator()(Env&, JTx& jt) const;
};

/**
 * Add PQKeySignature: the key's signature over the transaction's
 * multi-signing data for `signedFor`, by default the transaction's Account.
 */
class KeySig
{
private:
    Account key_;
    std::optional<AccountID> signedFor_;

public:
    explicit KeySig(Account key, std::optional<AccountID> signedFor = std::nullopt);

    void
    operator()(Env&, JTx& jt) const;
};

}  // namespace xrpl::test::jtx::pqkey
