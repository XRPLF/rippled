#pragma once

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/batch.h>
#include <test/jtx/fee.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/SField.h>

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

/**
 * PublicKeySet transactions and signatures by a uov key.
 */
namespace xrpl::test::jtx::publicKeySet {

/**
 * A PublicKeySet that publishes a key.
 *
 * @param account The account that sends it.
 * @param keyForm The key form to publish.
 * @return The transaction, with no fee and no signature.
 */
json::Value
set(Account const& account, Blob const& keyForm);

/**
 * A PublicKeySet that deletes a published key.
 *
 * @param account The account that sends it.
 * @param keyID The key id of the key to delete.
 * @return The transaction, with no signature.
 */
json::Value
del(Account const& account, AccountID const& keyID);

/**
 * A Batch inner PublicKeySet that publishes `key`, with the key's
 * KeySignature over the inner transaction.
 *
 * @param account The account of the inner transaction.
 * @param key The key to publish.
 * @param sequence The sequence of the inner transaction.
 * @return The inner transaction.
 */
batch::Inner
innerSet(Account const& account, UOVValidatorKey const& key, std::uint32_t sequence);

/**
 * The fee of a PublicKeySet that publishes a key: the base fee of the open
 * ledger and one base fee for each 10 of the 46,593 bytes of the key form.
 *
 * @param env The environment.
 * @return The fee.
 */
Fee
setFee(Env const& env);

/**
 * Sign a transaction with a uov key as a single signer, by default with the
 * key's account reference as SigningPubKey: as the transaction's signer, or
 * in a role signature field such as SponsorSignature.
 */
class Sig
{
private:
    UOVValidatorKey key_;
    SField const* subField_;
    Blob signingPubKey_;
    UOVValidatorKey signer_;

public:
    explicit Sig(UOVValidatorKey key, SField const* subField = nullptr);

    /**
     * Sign with another key under this key's reference: a signature that
     * does not verify with the key.
     *
     * @param signer The key that signs.
     * @return The changed funclet.
     */
    [[nodiscard]] Sig
    signedWith(UOVValidatorKey signer) const;

    /**
     * Put the key form in SigningPubKey in place of the reference.
     *
     * @return The changed funclet.
     */
    [[nodiscard]] Sig
    withKeyForm() const;

    void
    operator()(Env&, JTx& jt) const;
};

/**
 * One signer of a multi-signed transaction: an account key, or a uov key by
 * its account reference (or, with keyForm, by its key form).
 */
struct MultiSigner
{
    Account account;
    std::variant<Account, UOVValidatorKey> key;
    bool keyForm = false;
};

/**
 * Multi-sign a transaction with signers of any key type.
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
 * Add a BatchSigners entry signed by a uov key, by its account reference.
 */
class BatchSig
{
private:
    Account account_;
    UOVValidatorKey key_;

public:
    BatchSig(Account account, UOVValidatorKey key);

    void
    operator()(Env&, JTx& jt) const;
};

/**
 * Add KeySignature: the key's signature over the transaction's
 * multi-signing data for `signedFor`, by default the transaction's Account.
 */
class KeySig
{
private:
    UOVValidatorKey key_;
    std::optional<AccountID> signedFor_;

public:
    explicit KeySig(UOVValidatorKey key, std::optional<AccountID> signedFor = std::nullopt);

    void
    operator()(Env&, JTx& jt) const;
};

}  // namespace xrpl::test::jtx::publicKeySet
