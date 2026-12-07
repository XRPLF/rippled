#include <xrpl/protocol/PQPublicKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/digest.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl {
namespace {

// Rules keeps a reference to its presets, so each set lives as long as its Rules.
Rules const&
quantumRules()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets{featureQuantum};
    static Rules const kRules{kPresets};
    return kRules;
}

Rules const&
noQuantumRules()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets;
    static Rules const kRules{kPresets};
    return kRules;
}

struct DilithiumKey
{
    PublicKey pk;
    SecretKey sk;
    Blob keyForm;
    AccountID keyID;
};

DilithiumKey
dilithiumKey(std::string const& passphrase)
{
    auto [pk, sk] = generateKeyPair(KeyType::Dilithium, generateSeed(passphrase));
    auto keyForm = pq::makeKeyForm(pq::ParameterSet::MlDsa44, pk.slice());
    auto const keyID = calcAccountID(pk);
    return {.pk = pk, .sk = std::move(sk), .keyForm = std::move(keyForm), .keyID = keyID};
}

DilithiumKey const&
aliceKey()
{
    static DilithiumKey const kKey = dilithiumKey("alice");
    return kKey;
}

DilithiumKey const&
bobKey()
{
    static DilithiumKey const kKey = dilithiumKey("bob");
    return kKey;
}

// A PQPublicKey entry of `keyID` that holds `rawKey` with the type byte `type`.
std::shared_ptr<STLedgerEntry const>
keyEntry(AccountID const& keyID, Slice const& rawKey, std::uint8_t type = 0x02)
{
    auto sle = std::make_shared<STLedgerEntry>(keylet::pqPublicKey(keyID));
    sle->setFieldU8(sfPQPublicKeyType, type);
    sle->setFieldVL(sfPQPublicKeyData, rawKey);
    return sle;
}

// A lookup that gives the entry of `key` for its key id and no entry for any other.
STTx::PqKeyLookup
lookupOf(DilithiumKey const& key)
{
    return [&key](AccountID const& id) -> std::shared_ptr<STLedgerEntry const> {
        if (id != key.keyID)
            return nullptr;
        return keyEntry(id, key.pk.slice());
    };
}

// The transaction of `assemble`, sent by `account` and single-signed by `signer` under
// the account reference of `reference`.
STTx
signedByReference(
    TxType type,
    AccountID const& account,
    DilithiumKey const& reference,
    DilithiumKey const& signer,
    std::function<void(STObject&)> const& assemble = {})
{
    auto const fill = [&](STObject& object) {
        object.setAccountID(sfAccount, account);
        object.setFieldU32(sfSequence, 1);
        object.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
        object.setFieldVL(sfSigningPubKey, pq::makeAccountReference(reference.keyID));
        if (assemble)
            assemble(object);
    };
    STTx const unsignedTx{type, fill};
    Serializer data;
    data.add32(signingPrefix(SignatureRole::Transaction, false, quantumRules()));
    unsignedTx.addWithoutSigningFields(data);
    auto const signature = sign(signer.pk, signer.sk, data.slice());
    return STTx{type, [&](STObject& object) {
                    fill(object);
                    object.setFieldVL(sfTxnSignature, signature);
                }};
}

// What checkSign() gives: "Verified", "Deferred", or "error".
std::string
signatureCheck(STTx const& tx, Rules const& rules, STTx::PqKeyLookup const& lookup = {})
{
    auto const result = tx.checkSign(rules, lookup);
    if (!result)
        return "error";
    return *result == STTx::SignatureCheck::Verified ? "Verified" : "Deferred";
}

}  // namespace

TEST(PQPublicKeyTest, key_form_layout)
{
    auto const& key = aliceKey();
    ASSERT_EQ(key.keyForm.size(), 2 + PublicKey::kDilithiumSize);
    EXPECT_EQ(key.keyForm.size(), 1'314u);
    EXPECT_EQ(key.keyForm[0], 0xF0);
    EXPECT_EQ(key.keyForm[1], 0x02);
    EXPECT_EQ(pq::rawKey(makeSlice(key.keyForm)), key.pk.slice());
    EXPECT_EQ(pq::keyFormParameterSet(makeSlice(key.keyForm)), pq::ParameterSet::MlDsa44);
    EXPECT_TRUE(pq::isKeyForm(makeSlice(key.keyForm)));
}

TEST(PQPublicKeyTest, key_form_of_a_wrong_prefix_type_or_size)
{
    auto const& form = aliceKey().keyForm;

    auto wrongPrefix = form;
    wrongPrefix[0] = 0xF1;
    auto wrongType = form;
    wrongType[1] = 0x01;
    auto shortForm = form;
    shortForm.pop_back();
    auto longForm = form;
    longForm.push_back(0);

    for (auto const& bad : {wrongPrefix, wrongType, shortForm, longForm})
    {
        EXPECT_EQ(pq::keyFormParameterSet(makeSlice(bad)), std::nullopt);
        EXPECT_FALSE(pq::isKeyForm(makeSlice(bad)));
    }
    // The raw key alone is not a key form.
    EXPECT_FALSE(pq::isKeyForm(aliceKey().pk.slice()));
}

TEST(PQPublicKeyTest, account_reference_layout)
{
    auto const& key = aliceKey();
    auto const reference = pq::makeAccountReference(key.keyID);
    ASSERT_EQ(reference.size(), pq::kAccountReferenceBytes);
    EXPECT_EQ(reference.size(), 21u);
    EXPECT_EQ(reference[0], 0xF1);
    EXPECT_TRUE(pq::isAccountReference(makeSlice(reference)));
    EXPECT_EQ(pq::accountReferenceKeyID(makeSlice(reference)), key.keyID);

    // Serialized as a VL field, a reference with its 1-byte length is 1,292 bytes shorter than
    // the raw key with its 2-byte length.
    EXPECT_EQ((2 + PublicKey::kDilithiumSize) - (1 + reference.size()), 1'292u);

    Blob wrongPrefix = reference;
    wrongPrefix[0] = 0xF2;
    Blob const shortRef(reference.begin(), reference.end() - 1);
    Blob longRef = reference;
    longRef.push_back(0);
    for (auto const& bad : {wrongPrefix, shortRef, longRef})
        EXPECT_FALSE(pq::isAccountReference(makeSlice(bad)));
}

TEST(PQPublicKeyTest, validator_reference_is_f2_and_sha512_half_of_the_key_form)
{
    auto const& key = aliceKey();
    auto const reference = pq::makeValidatorReference(makeSlice(key.keyForm));
    ASSERT_EQ(reference.size(), pq::kValidatorReferenceBytes);
    EXPECT_EQ(reference.size(), 33u);
    EXPECT_EQ(reference[0], 0xF2);
    auto const hash = sha512Half(makeSlice(key.keyForm));
    EXPECT_EQ(Slice(reference.data() + 1, 32), Slice(hash.data(), hash.size()));
    EXPECT_TRUE(pq::isValidatorReference(makeSlice(reference)));
    EXPECT_FALSE(pq::isAccountReference(makeSlice(reference)));

    Blob wrongPrefix = reference;
    wrongPrefix[0] = 0xF1;
    EXPECT_FALSE(pq::isValidatorReference(makeSlice(wrongPrefix)));
}

TEST(PQPublicKeyTest, key_id_is_the_account_id_of_the_key)
{
    auto const& key = aliceKey();
    EXPECT_EQ(pq::calcKeyID(pq::ParameterSet::MlDsa44, key.pk.slice()), calcAccountID(key.pk));
    EXPECT_NE(
        pq::calcKeyID(pq::ParameterSet::MlDsa44, key.pk.slice()),
        pq::calcKeyID(pq::ParameterSet::MlDsa44, bobKey().pk.slice()));
}

TEST(PQPublicKeyTest, references_as_public_keys)
{
    auto const& key = aliceKey();
    auto const account = pq::makeAccountReference(key.keyID);
    PublicKey const accountKey{makeSlice(account)};
    EXPECT_EQ(accountKey.size(), 21u);
    EXPECT_EQ(accountKey.slice(), makeSlice(account));
    EXPECT_EQ(calcAccountID(accountKey), key.keyID);

    auto const validator = pq::makeValidatorReference(makeSlice(key.keyForm));
    PublicKey const validatorKey{makeSlice(validator)};
    EXPECT_EQ(validatorKey.size(), 33u);
    EXPECT_EQ(validatorKey.slice(), makeSlice(validator));

    // A key form is not a public key.
    EXPECT_EQ(publicKeyType(makeSlice(key.keyForm)), std::nullopt);
}

TEST(PQPublicKeyTest, public_key_type_with_and_without_rules)
{
    auto const& key = aliceKey();
    auto const account = pq::makeAccountReference(key.keyID);
    auto const validator = pq::makeValidatorReference(makeSlice(key.keyForm));

    // With no rules, a reference is a Dilithium key: the type of the key it names.
    EXPECT_EQ(publicKeyType(makeSlice(account)), KeyType::Dilithium);
    EXPECT_EQ(publicKeyType(makeSlice(validator)), KeyType::Dilithium);

    // The rules of a ledger accept no reference, with or without Quantum.
    for (auto const* rules : {&quantumRules(), &noQuantumRules()})
    {
        EXPECT_EQ(publicKeyType(makeSlice(account), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(makeSlice(validator), *rules), std::nullopt);
    }
    EXPECT_EQ(publicKeyType(key.pk.slice(), quantumRules()), KeyType::Dilithium);
}

TEST(PQPublicKeyTest, signing_key_account_id)
{
    auto const& key = aliceKey();
    auto const account = pq::makeAccountReference(key.keyID);
    auto const validator = pq::makeValidatorReference(makeSlice(key.keyForm));
    auto const secp = generateKeyPair(KeyType::Secp256k1, generateSeed("secp")).first;

    EXPECT_EQ(pq::signingKeyAccountID(makeSlice(account), quantumRules()), key.keyID);
    EXPECT_TRUE(pq::isSigningKey(makeSlice(account), quantumRules()));
    EXPECT_EQ(pq::signingKeyAccountID(key.pk.slice(), quantumRules()), key.keyID);
    EXPECT_EQ(pq::signingKeyAccountID(makeSlice(validator), quantumRules()), std::nullopt);
    EXPECT_FALSE(pq::isSigningKey(makeSlice(validator), quantumRules()));

    // Without Quantum a reference names no account.
    EXPECT_EQ(pq::signingKeyAccountID(makeSlice(account), noQuantumRules()), std::nullopt);
    EXPECT_FALSE(pq::isSigningKey(makeSlice(account), noQuantumRules()));

    for (auto const* rules : {&quantumRules(), &noQuantumRules()})
        EXPECT_EQ(pq::signingKeyAccountID(secp.slice(), *rules), calcAccountID(secp));
}

TEST(PQPublicKeyTest, sttx_reference_resolved_by_the_lookup)
{
    auto const& key = aliceKey();
    auto const tx = signedByReference(ttACCOUNT_SET, key.keyID, key, key);

    // With no lookup, or a lookup that has no entry, the signature is left for a later check.
    EXPECT_EQ(signatureCheck(tx, quantumRules()), "Deferred");
    EXPECT_EQ(
        signatureCheck(tx, quantumRules(), [](AccountID const&) { return nullptr; }), "Deferred");
    EXPECT_EQ(signatureCheck(tx, quantumRules(), lookupOf(key)), "Verified");

    // Without Quantum a reference verifies no signature.
    EXPECT_EQ(signatureCheck(tx, noQuantumRules(), lookupOf(key)), "error");
}

TEST(PQPublicKeyTest, sttx_entry_that_the_key_id_does_not_name)
{
    auto const& key = aliceKey();
    auto const tx = signedByReference(ttACCOUNT_SET, key.keyID, key, key);

    // An entry of another type byte.
    EXPECT_EQ(
        signatureCheck(
            tx,
            quantumRules(),
            [&key](AccountID const& id) { return keyEntry(id, key.pk.slice(), 0x01); }),
        "error");
    // An entry that holds another key.
    EXPECT_EQ(
        signatureCheck(
            tx,
            quantumRules(),
            [](AccountID const& id) { return keyEntry(id, bobKey().pk.slice()); }),
        "error");
    // An entry whose key has the wrong size.
    Blob const shortKey(key.pk.slice().begin(), key.pk.slice().end() - 1);
    EXPECT_EQ(
        signatureCheck(
            tx,
            quantumRules(),
            [&shortKey](AccountID const& id) { return keyEntry(id, makeSlice(shortKey)); }),
        "error");
}

TEST(PQPublicKeyTest, sttx_signature_of_another_key)
{
    auto const& key = aliceKey();
    auto const tx = signedByReference(ttACCOUNT_SET, key.keyID, key, bobKey());
    EXPECT_EQ(signatureCheck(tx, quantumRules(), lookupOf(key)), "error");
}

TEST(PQPublicKeyTest, sttx_published_key_signs_its_own_pq_key_set)
{
    auto const& key = aliceKey();

    // Signed by the reference of the key that it publishes: no lookup is needed.
    auto const tx = signedByReference(ttPQ_KEY_SET, key.keyID, key, key, [&key](STObject& object) {
        object.setFieldVL(sfPQPublicKey, key.keyForm);
    });
    EXPECT_EQ(tx.publishedPqKeyID(), key.keyID);
    EXPECT_EQ(signatureCheck(tx, quantumRules()), "Verified");

    // The published key does not stand in for the reference of another key.
    auto const other =
        signedByReference(ttPQ_KEY_SET, key.keyID, bobKey(), bobKey(), [&key](STObject& object) {
            object.setFieldVL(sfPQPublicKey, key.keyForm);
        });
    EXPECT_EQ(signatureCheck(other, quantumRules()), "Deferred");
}

TEST(PQPublicKeyTest, sttx_pq_key_signature)
{
    auto const& key = aliceKey();
    auto const sender = generateKeyPair(KeyType::Secp256k1, generateSeed("sender"));
    auto const account = calcAccountID(sender.first);

    // A PQKeySet of `account` that publishes the key of `key`, with a PQKeySignature by `signer`.
    auto const make = [&](DilithiumKey const& signer) {
        auto const fill = [&](STObject& object) {
            object.setAccountID(sfAccount, account);
            object.setFieldU32(sfSequence, 1);
            object.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
            object.setFieldVL(sfPQPublicKey, key.keyForm);
            object.setFieldVL(sfSigningPubKey, sender.first.slice());
        };
        STTx const unsignedTx{ttPQ_KEY_SET, fill};
        auto const keyData = buildMultiSigningData(
            unsignedTx, account, signingPrefix(SignatureRole::Transaction, true, quantumRules()));
        auto const keySignature = sign(signer.pk, signer.sk, keyData.slice());
        STTx tx{ttPQ_KEY_SET, [&](STObject& object) {
                    fill(object);
                    object.setFieldVL(sfPQKeySignature, keySignature);
                }};
        tx.sign(sender.first, sender.second);
        return tx;
    };

    // checkSign verifies the account's own signature only: PQKeySet::preflightSigValidated
    // verifies PQKeySignature.
    EXPECT_EQ(signatureCheck(make(key), quantumRules()), "Verified");
    EXPECT_EQ(signatureCheck(make(bobKey()), quantumRules()), "Verified");
}

TEST(PQPublicKeyTest, sttx_lists_its_references)
{
    auto const& alice = aliceKey();
    auto const& bob = bobKey();
    auto const tx = signedByReference(ttACCOUNT_SET, alice.keyID, alice, alice, [&](STObject& o) {
        auto sponsor = STObject::makeInnerObject(sfSponsorSignature);
        sponsor.setFieldVL(sfSigningPubKey, pq::makeAccountReference(bob.keyID));
        o.setFieldObject(sfSponsorSignature, sponsor);
    });
    std::vector<AccountID> const expected{alice.keyID, bob.keyID};
    EXPECT_EQ(tx.pqKeyReferences(), expected);
}

TEST(PQPublicKeyTest, published_key_id_of_each_constructor)
{
    auto const& key = aliceKey();
    auto const account =
        calcAccountID(generateKeyPair(KeyType::Secp256k1, generateSeed("s")).first);

    STTx const assembled{ttPQ_KEY_SET, [&](STObject& object) {
                             object.setAccountID(sfAccount, account);
                             object.setFieldVL(sfPQPublicKey, key.keyForm);
                         }};
    EXPECT_EQ(assembled.publishedPqKeyID(), key.keyID);

    Serializer serialized;
    assembled.add(serialized);
    SerialIter sit{serialized.slice()};
    STTx const fromBytes{sit};
    EXPECT_EQ(fromBytes.publishedPqKeyID(), key.keyID);

    STTx const fromObject{STObject{SerialIter{serialized.slice()}, sfTransaction}};
    EXPECT_EQ(fromObject.publishedPqKeyID(), key.keyID);

    // A delete, a malformed key form and another transaction type publish no key.
    STTx const deletesKey{ttPQ_KEY_SET, [&](STObject& object) {
                              object.setAccountID(sfAccount, account);
                              object.setFieldH160(sfPQKeyID, key.keyID);
                          }};
    EXPECT_EQ(deletesKey.publishedPqKeyID(), std::nullopt);
    auto badForm = key.keyForm;
    badForm[1] = 0x01;
    STTx const malformed{ttPQ_KEY_SET, [&](STObject& object) {
                             object.setAccountID(sfAccount, account);
                             object.setFieldVL(sfPQPublicKey, badForm);
                         }};
    EXPECT_EQ(malformed.publishedPqKeyID(), std::nullopt);
    STTx const payment{
        ttPAYMENT, [&](STObject& object) { object.setAccountID(sfAccount, account); }};
    EXPECT_EQ(payment.publishedPqKeyID(), std::nullopt);
}

}  // namespace xrpl
