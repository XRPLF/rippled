#include <xrpl/protocol_autogen/transactions/PublicKeySet.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol_autogen/ledger_entries/AccountRoot.h>
#include <xrpl/protocol_autogen/transactions/AccountDelete.h>
#include <xrpl/protocol_autogen/transactions/Payment.h>
#include <xrpl/protocol_autogen/transactions/SetRegularKey.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <helpers/TxTest.h>
#include <helpers/UOVVectors.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

namespace {

// The uov key of a test vector.
struct VectorKey
{
    Blob seed;
    Blob keyForm;
    AccountID keyID;
};

Blob
unhex(std::string_view hex)
{
    auto blob = strUnHex(hex);
    if (!blob)
        Throw<std::invalid_argument>("bad hex in a UOV test vector");
    return *blob;
}

// The key of vector `index`, made once for the cases that share it.
VectorKey const&
vectorKey(std::size_t index)
{
    static auto const kKeys = [] {
        std::array<VectorKey, std::size(kVectors)> keys;
        for (std::size_t i = 0; i < keys.size(); ++i)
        {
            keys[i].seed = unhex(kVectors[i].seed);
            auto keyForm =
                uov::publicKeyFromSeed(uov::ParameterSet::UovIp, makeSlice(keys[i].seed));
            if (!keyForm)
                Throw<std::runtime_error>("uov::publicKeyFromSeed failed");
            keys[i].keyForm = std::move(*keyForm);
            if (!keys[i].keyID.parseHex(kVectors[i].keyID))
                Throw<std::invalid_argument>("bad key id in a UOV test vector");
        }
        return keys;
    }();
    return kKeys.at(index);
}

Blob
uovSign(VectorKey const& key, Slice const& data)
{
    auto signature = uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), data);
    if (!signature)
        Throw<std::runtime_error>("uov::sign failed");
    return std::move(*signature);
}

// The fee of a PublicKeySet that publishes an OV-Ip key form.
XRPAmount
publishFee(TxTest const& env)
{
    return env.getOpenLedger().fees().base + XRPAmount{46'593};
}

XRPAmount
balance(TxTest const& env, AccountID const& account)
{
    return env.getAccountRoot(account).getBalance().xrp();
}

std::uint32_t
ownerCount(TxTest const& env, AccountID const& account)
{
    return env.getAccountRoot(account).getOwnerCount();
}

// The fields of a PublicKeySet of `account` that publishes `keyForm` for `fee`, at the next
// sequence of the account, for the signature of the key `signingPubKey`.
STObject
publishFields(
    TxTest const& env,
    AccountID const& account,
    Blob const& keyForm,
    Slice const& signingPubKey,
    XRPAmount fee)
{
    auto fields =
        transactions::PublicKeySetBuilder{
            account, env.getAccountRoot(account).getSequence(), STAmount{fee}}
            .setKeyForm(makeSlice(keyForm))
            .getSTObject();
    fields.setFieldVL(sfSigningPubKey, signingPubKey);
    return fields;
}

// The fields of a PublicKeySet of `account` that deletes the entry of `keyID` for the base fee, at
// the next sequence of the account, for the signature of the key `signingPubKey`.
STObject
deleteFields(
    TxTest const& env,
    AccountID const& account,
    AccountID const& keyID,
    Slice const& signingPubKey)
{
    auto fields =
        transactions::PublicKeySetBuilder{
            account,
            env.getAccountRoot(account).getSequence(),
            STAmount{env.getOpenLedger().fees().base}}
            .setKeyID(uint160::fromVoid(keyID.data()))
            .getSTObject();
    fields.setFieldVL(sfSigningPubKey, signingPubKey);
    return fields;
}

// The KeySignature of `key` over `fields`, made for the account `signedFor`.
Blob
keySignature(STObject const& fields, VectorKey const& key, AccountID const& signedFor)
{
    auto const data = buildMultiSigningData(fields, signedFor, HashPrefix::TxMultiSign);
    return uovSign(key, data.slice());
}

// `fields` as a transaction with the signature of the classical key of `signer`.
std::shared_ptr<STTx const>
signedBy(STObject fields, Account const& signer)
{
    auto const type = publicKeyType(signer.pk());
    if (!type)
        Throw<std::invalid_argument>("signedBy: the signer has no classical key");
    sign(fields, HashPrefix::TxSign, *type, signer.sk(), sfTxnSignature);
    return std::make_shared<STTx const>(std::move(fields));
}

// `fields` as a transaction with the signature of the uov key `key`.
std::shared_ptr<STTx const>
signedByKey(TxTest const& env, STObject fields, VectorKey const& key)
{
    Serializer data;
    data.add32(signingPrefix(SignatureRole::Transaction, false, env.getRules()));
    fields.addWithoutSigningFields(data);
    fields.setFieldVL(sfTxnSignature, uovSign(key, data.slice()));
    return std::make_shared<STTx const>(std::move(fields));
}

// A PublicKeySet of `account`, signed by its classical key, that publishes the key form of `key`
// for `fee` with the KeySignature of `key`.
std::shared_ptr<STTx const>
publishWithKeySignature(
    TxTest const& env,
    Account const& account,
    VectorKey const& key,
    XRPAmount fee)
{
    auto fields = publishFields(env, account, key.keyForm, account.pk().slice(), fee);
    fields.setFieldVL(sfKeySignature, keySignature(fields, key, account));
    return signedBy(std::move(fields), account);
}

// The metadata of the transaction `id` in the last closed ledger; null when the ledger does not
// hold it.
std::shared_ptr<STObject const>
closedMetadata(TxTest const& env, UInt256 const& id)
{
    return env.getClosedLedger().txRead(id).second;
}

// The `fields` object (sfNewFields or sfFinalFields) of each PublishedKey node in `meta`.
std::vector<STObject>
pqPublicKeyNodeFields(STObject const& meta, SField const& fields)
{
    std::vector<STObject> found;
    for (auto const& node : meta.getFieldArray(sfAffectedNodes))
    {
        if (node.getFieldU16(sfLedgerEntryType) == ltPUBLISHED_KEY && node.isFieldPresent(fields))
            found.push_back(node.getFieldObject(fields));
    }
    return found;
}

}  // namespace

TEST(PublicKeySetTest, publish_self_signed)
{
    TxTest env;

    // The key is the account's master key.
    auto const& key = vectorKey(0);
    ASSERT_EQ(
        env.submit(
               transactions::PaymentBuilder{Account::kMaster, key.keyID, XRP(10'000)},
               Account::kMaster)
            .ter,
        tesSUCCESS);
    env.close();
    auto const before = balance(env, key.keyID);

    auto const published = env.submit(signedByKey(
        env,
        publishFields(
            env,
            key.keyID,
            key.keyForm,
            makeSlice(uov::makeAccountReference(key.keyID)),
            publishFee(env)),
        key));
    EXPECT_EQ(published.ter, tesSUCCESS);
    env.close();

    // The metadata holds the new entry without its key.
    auto const meta = closedMetadata(env, published.tx->getTransactionID());
    ASSERT_TRUE(meta);
    EXPECT_LT(meta->getSerializer().size(), 1'000u);
    auto const created = pqPublicKeyNodeFields(*meta, sfNewFields);
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(created[0].at(sfOwner), key.keyID);
    EXPECT_FALSE(created[0].isFieldPresent(sfPublicKeyData));

    auto const sle = env.getOpenLedger().read(keylet::publishedKey(key.keyID));
    ASSERT_TRUE(sle);
    EXPECT_EQ(sle->at(sfOwner), key.keyID);
    EXPECT_EQ(sle->at(sfPublicKeyType), 0x01);
    // The entry holds the key form without its two prefix bytes.
    auto const data = sle->at(sfPublicKeyData);
    ASSERT_EQ(data.size(), 46'591u);
    EXPECT_TRUE(std::equal(data.begin(), data.end(), key.keyForm.begin() + 2));
    EXPECT_EQ(ownerCount(env, key.keyID), 1u);
    EXPECT_EQ(
        before - balance(env, key.keyID), env.getOpenLedger().fees().base + XRPAmount{46'593});

    // The key is the regular key of an account whose master key is secp256k1.
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));
    auto const& regular = vectorKey(1);
    EXPECT_EQ(
        env.submit(transactions::SetRegularKeyBuilder{alice}.setRegularKey(regular.keyID), alice)
            .ter,
        tesSUCCESS);
    env.close();

    EXPECT_EQ(
        env.submit(signedByKey(
                       env,
                       publishFields(
                           env,
                           alice,
                           regular.keyForm,
                           makeSlice(uov::makeAccountReference(regular.keyID)),
                           publishFee(env)),
                       regular))
            .ter,
        tesSUCCESS);
    env.close();
    auto const sleRegular = env.getOpenLedger().read(keylet::publishedKey(regular.keyID));
    ASSERT_TRUE(sleRegular);
    EXPECT_EQ(sleRegular->at(sfOwner), alice.id());
}

TEST(PublicKeySetTest, publish_with_key_signature)
{
    TxTest env;
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tesSUCCESS);
    env.close();

    auto const sle = env.getOpenLedger().read(keylet::publishedKey(key.keyID));
    ASSERT_TRUE(sle);
    EXPECT_EQ(sle->at(sfOwner), alice.id());
    EXPECT_EQ(ownerCount(env, alice), 1u);
}

TEST(PublicKeySetTest, copied_key_is_refused)
{
    TxTest env;
    Account const alice{"alice"};
    Account const bob{"bob"};
    env.createAccount(alice, XRP(10'000));
    env.createAccount(bob, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tesSUCCESS);
    env.close();
    EXPECT_EQ(
        env.submit(signedBy(deleteFields(env, alice, key.keyID, alice.pk().slice()), alice)).ter,
        tesSUCCESS);
    env.close();

    // Bob holds the key form that alice published, not its secret.
    EXPECT_EQ(
        env
            .submit(signedBy(
                publishFields(env, bob, key.keyForm, bob.pk().slice(), publishFee(env)), bob))
            .ter,
        temMALFORMED);
    {
        auto fields = publishFields(env, bob, key.keyForm, bob.pk().slice(), publishFee(env));
        fields.setFieldVL(sfKeySignature, keySignature(fields, vectorKey(2), bob));
        EXPECT_EQ(env.submit(signedBy(std::move(fields), bob)).ter, temINVALID);
    }
    {
        auto fields = publishFields(env, bob, key.keyForm, bob.pk().slice(), publishFee(env));
        fields.setFieldVL(sfKeySignature, keySignature(fields, key, alice));
        EXPECT_EQ(env.submit(signedBy(std::move(fields), bob)).ter, temINVALID);
    }
    env.close();

    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, bob), 0u);
}

TEST(PublicKeySetTest, malformed)
{
    TxTest env;
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));

    auto const& key = vectorKey(1);
    // A signature of the right length, so that only the field under test is wrong.
    Blob const anySignature(135, 0xAA);

    // Neither field, and both.
    EXPECT_EQ(env.submit(transactions::PublicKeySetBuilder{alice}, alice).ter, temMALFORMED);
    {
        auto fields = publishFields(env, alice, key.keyForm, alice.pk().slice(), publishFee(env));
        fields.setFieldH160(sfKeyID, uint160::fromVoid(key.keyID.data()));
        fields.setFieldVL(sfKeySignature, keySignature(fields, key, alice));
        EXPECT_EQ(env.submit(signedBy(std::move(fields), alice)).ter, temMALFORMED);
    }

    // A key form one byte short, and one with an unknown type byte.
    Blob shortKey = key.keyForm;
    shortKey.pop_back();
    Blob unknownType = key.keyForm;
    unknownType[1] = 0x02;
    for (auto const& keyForm : {shortKey, unknownType})
    {
        auto fields = publishFields(env, alice, keyForm, alice.pk().slice(), publishFee(env));
        fields.setFieldVL(sfKeySignature, anySignature);
        EXPECT_EQ(env.submit(signedBy(std::move(fields), alice)).ter, temMALFORMED);
    }

    // A KeySignature one byte short, and one on a deletion.
    {
        auto fields = publishFields(env, alice, key.keyForm, alice.pk().slice(), publishFee(env));
        fields.setFieldVL(sfKeySignature, Blob(134, 0xAA));
        EXPECT_EQ(env.submit(signedBy(std::move(fields), alice)).ter, temMALFORMED);
    }
    {
        auto fields = deleteFields(env, alice, key.keyID, alice.pk().slice());
        fields.setFieldVL(sfKeySignature, anySignature);
        EXPECT_EQ(env.submit(signedBy(std::move(fields), alice)).ter, temMALFORMED);
    }
    env.close();

    EXPECT_EQ(ownerCount(env, alice), 0u);
}

TEST(PublicKeySetTest, duplicate_missing_and_foreign_entries)
{
    TxTest env;
    Account const alice{"alice"};
    Account const bob{"bob"};
    env.createAccount(alice, XRP(10'000));
    env.createAccount(bob, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tesSUCCESS);
    env.close();

    // The holder publishes the same key again, from either account.
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tecDUPLICATE);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, bob, key, publishFee(env))).ter, tecDUPLICATE);

    // A key id with no entry, and alice's entry deleted by bob.
    EXPECT_EQ(
        env.submit(
               signedBy(deleteFields(env, alice, vectorKey(2).keyID, alice.pk().slice()), alice))
            .ter,
        tecNO_ENTRY);
    EXPECT_EQ(
        env.submit(signedBy(deleteFields(env, bob, key.keyID, bob.pk().slice()), bob)).ter,
        tecNO_PERMISSION);
    env.close();

    EXPECT_TRUE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, alice), 1u);
    EXPECT_EQ(ownerCount(env, bob), 0u);
}

TEST(PublicKeySetTest, delete_by_owner)
{
    TxTest env;
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tesSUCCESS);
    env.close();
    EXPECT_EQ(ownerCount(env, alice), 1u);

    auto const before = balance(env, alice);
    auto const deleted =
        env.submit(signedBy(deleteFields(env, alice, key.keyID, alice.pk().slice()), alice));
    EXPECT_EQ(deleted.ter, tesSUCCESS);
    env.close();

    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, alice), 0u);
    // The metadata holds the deleted entry without its key.
    auto const meta = closedMetadata(env, deleted.tx->getTransactionID());
    ASSERT_TRUE(meta);
    EXPECT_LT(meta->getSerializer().size(), 1'000u);
    auto const removed = pqPublicKeyNodeFields(*meta, sfFinalFields);
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0].at(sfOwner), alice.id());
    EXPECT_FALSE(removed[0].isFieldPresent(sfPublicKeyData));
    // A deletion pays the base fee only.
    EXPECT_EQ(before - balance(env, alice), env.getOpenLedger().fees().base);
}

TEST(PublicKeySetTest, account_delete_removes_the_entries)
{
    TxTest env;
    Account const alice{"alice"};
    Account const bob{"bob"};
    env.createAccount(alice, XRP(10'000));
    env.createAccount(bob, XRP(10'000));

    auto const& key = vectorKey(1);
    auto const& second = vectorKey(2);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, tesSUCCESS);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, second, publishFee(env))).ter, tesSUCCESS);
    env.close();

    // An account is deleted only when the ledger sequence is 255 past its own.
    auto const aliceSequence = env.getAccountRoot(alice).getSequence();
    while (env.getOpenLedger().seq() < aliceSequence + 255)
        env.close();
    auto fields =
        transactions::AccountDeleteBuilder{
            alice, bob, aliceSequence, STAmount{env.getOpenLedger().fees().increment}}
            .getSTObject();
    fields.setFieldVL(sfSigningPubKey, alice.pk().slice());
    auto const deleted = env.submit(signedBy(std::move(fields), alice));
    EXPECT_EQ(deleted.ter, tesSUCCESS);
    env.close();

    EXPECT_FALSE(env.getOpenLedger().read(keylet::account(alice.id())));
    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(second.keyID)));
    // The metadata holds the two deleted entries without their keys.
    auto const meta = closedMetadata(env, deleted.tx->getTransactionID());
    ASSERT_TRUE(meta);
    EXPECT_LT(meta->getSerializer().size(), 2'000u);
    auto const removed = pqPublicKeyNodeFields(*meta, sfFinalFields);
    ASSERT_EQ(removed.size(), 2u);
    EXPECT_FALSE(removed[0].isFieldPresent(sfPublicKeyData));
    EXPECT_FALSE(removed[1].isFieldPresent(sfPublicKeyData));
}

TEST(PublicKeySetTest, byte_fee)
{
    TxTest env;
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(
                       env, alice, key, env.getOpenLedger().fees().base + XRPAmount{46'593 - 1}))
            .ter,
        telINSUF_FEE_P);
    env.close();
    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));

    auto const before = balance(env, alice);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(
                       env, alice, key, env.getOpenLedger().fees().base + XRPAmount{46'593}))
            .ter,
        tesSUCCESS);
    env.close();
    EXPECT_TRUE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(before - balance(env, alice), env.getOpenLedger().fees().base + XRPAmount{46'593});
}

TEST(PublicKeySetTest, owner_reserve)
{
    TxTest env;
    Account const carol{"carol"};
    auto const fees = env.getOpenLedger().fees();
    // After the fee, carol holds the account reserve and nothing for an owned entry.
    env.createAccount(carol, fees.accountReserve(0, 1) + fees.base + XRPAmount{46'593});

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, carol, key, publishFee(env))).ter,
        tecINSUFFICIENT_RESERVE);
    env.close();
    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, carol), 0u);

    EXPECT_EQ(
        env.submit(
               transactions::PaymentBuilder{
                   Account::kMaster, carol, fees.increment + fees.base + XRPAmount{46'593}},
               Account::kMaster)
            .ter,
        tesSUCCESS);
    env.close();
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, carol, key, publishFee(env))).ter, tesSUCCESS);
    env.close();
    EXPECT_TRUE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, carol), 1u);
}

TEST(PublicKeySetTest, disabled_without_quantum_uov)
{
    TxTest env{allFeatures() - featureQuantumUOV};
    Account const alice{"alice"};
    env.createAccount(alice, XRP(10'000));

    auto const& key = vectorKey(1);
    EXPECT_EQ(
        env.submit(publishWithKeySignature(env, alice, key, publishFee(env))).ter, temDISABLED);
    EXPECT_EQ(
        env.submit(signedBy(deleteFields(env, alice, key.keyID, alice.pk().slice()), alice)).ter,
        temDISABLED);
    env.close();

    EXPECT_FALSE(env.getOpenLedger().read(keylet::publishedKey(key.keyID)));
    EXPECT_EQ(ownerCount(env, alice), 0u);
}

}  // namespace xrpl::test
