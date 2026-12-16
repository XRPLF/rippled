#include <xrpl/protocol/KeyForm.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/digest.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

using namespace xrpl;

namespace {

// The tests use two rows of their own. Row R has the size and type byte of the
// Dilithium row of kKeyAlgorithms. A signed object can carry a key of row R itself, and the key id
// is the hash of the key. A signed object carries a key of row F by reference only, and the key id
// is the hash of the key form.
constexpr KeyAlgorithm kKeyFormRowR{
    .type = KeyType::Secp256k1,
    .publicKeySize = 1'312,
    .headers = {},
    .minSignatureSize = 0,
    .maxSignatureSize = 0,
    .roles = KeyRole::Account,
    .amendment = nullptr,
    .keyFormType = 0x02,
    .carriage = KeyCarriage::ReferenceAllowed,
    .keyIdRule = KeyIdRule::RawKey,
    .secretKeySize = 0,
    .operations = nullptr,
};

constexpr KeyAlgorithm kKeyFormRowF{
    .type = KeyType::Secp256k1,
    .publicKeySize = 46'591,
    .headers = {},
    .minSignatureSize = 0,
    .maxSignatureSize = 0,
    .roles = KeyRole::Account,
    .amendment = nullptr,
    .keyFormType = 0x01,
    .carriage = KeyCarriage::ReferenceRequired,
    .keyIdRule = KeyIdRule::KeyForm,
    .secretKeySize = 0,
    .operations = nullptr,
};

// The key of the known answers: byte i is i % 251.
Blob
keyFormTestKey(std::size_t size)
{
    Blob key(size);
    for (std::size_t i = 0; i != size; ++i)
        key[i] = static_cast<std::uint8_t>(i % 251);
    return key;
}

// The known answers are the output of this command, which does not run the
// code under test:
//
// python3 -c "
// import hashlib
// def key(n): return bytes(i % 251 for i in range(n))
// def kid(b): return hashlib.new('ripemd160', hashlib.sha256(b).digest()).hexdigest().upper()
// def ref(f): return 'F2' + hashlib.sha512(f).digest()[:32].hex().upper()
// for name, n, t in (('R', 1312, 2), ('F', 46591, 1)):
//     k = key(n); f = bytes([0xF0, t]) + k
//     print(name, 'raw', kid(k), 'form', kid(f), 'ref', ref(f),
//           'first', f[:4].hex(), 'last', f[-2:].hex())
// "
constexpr char const* kRowRKeyIdOfRawKey = "AB3F7DF9A104EE975C52A7F90EA0D70F97E64B02";
constexpr char const* kRowRValidatorReference =
    "F2B35B33E6803B544FD12B090482E81F4C73FD6C829D4A887CE15DA6B25D7CB640";
constexpr char const* kRowFKeyIdOfRawKey = "C01954FB37413BC45CF06E4B671E03C02434267D";
constexpr char const* kRowFKeyIdOfKeyForm = "8D7EF5D8F38D530B7E1E8050C74D96B898A1AA95";
constexpr char const* kRowFValidatorReference =
    "F2DAE603A6CF33C5BB86E882D9EAC81777C57751994A647B2F116CE238F207B0B5";

}  // namespace

TEST(KeyForm, key_form_is_the_prefix_the_type_byte_and_the_key)
{
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    auto const formR = makeKeyForm(kKeyFormRowR, makeSlice(keyR));
    ASSERT_EQ(formR.size(), 1'314u);
    EXPECT_EQ(formR[0], 0xF0);
    EXPECT_EQ(formR[1], 0x02);
    EXPECT_EQ(formR[2], 0x00);
    EXPECT_EQ(formR[3], 0x01);
    EXPECT_EQ(formR[1'312], 0x37);
    EXPECT_EQ(formR[1'313], 0x38);
    EXPECT_EQ(rawKey(makeSlice(formR)), makeSlice(keyR));

    auto const keyF = keyFormTestKey(kKeyFormRowF.publicKeySize);
    auto const formF = makeKeyForm(kKeyFormRowF, makeSlice(keyF));
    ASSERT_EQ(formF.size(), 46'593u);
    EXPECT_EQ(formF[0], 0xF0);
    EXPECT_EQ(formF[1], 0x01);
    EXPECT_EQ(formF[2], 0x00);
    EXPECT_EQ(formF[3], 0x01);
    EXPECT_EQ(formF[46'591], 0x9A);
    EXPECT_EQ(formF[46'592], 0x9B);
    EXPECT_EQ(rawKey(makeSlice(formF)), makeSlice(keyF));
}

TEST(KeyForm, key_id_is_the_hash_that_the_rule_of_the_row_names)
{
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    EXPECT_EQ(strHex(calcKeyID(kKeyFormRowR, makeSlice(keyR))), kRowRKeyIdOfRawKey);

    auto const keyF = keyFormTestKey(kKeyFormRowF.publicKeySize);
    auto const idF = calcKeyID(kKeyFormRowF, makeSlice(keyF));
    EXPECT_EQ(strHex(idF), kRowFKeyIdOfKeyForm);

    // The id under KeyIdRule::KeyForm is the hash of the bytes of the key form.
    auto const formF = makeKeyForm(kKeyFormRowF, makeSlice(keyF));
    RipeshaHasher hasher;
    hasher(formF.data(), formF.size());
    EXPECT_EQ(idF, AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(hasher)));

    // The two rules give different ids for one key.
    auto rawKeyRule = kKeyFormRowF;
    rawKeyRule.keyIdRule = KeyIdRule::RawKey;
    auto const idOfRawKey = calcKeyID(rawKeyRule, makeSlice(keyF));
    EXPECT_EQ(strHex(idOfRawKey), kRowFKeyIdOfRawKey);
    EXPECT_NE(idOfRawKey, idF);

    // Under KeyIdRule::RawKey the id is the account id of a key.
    auto const seed = generateSeed("masterpassphrase");
    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        ASSERT_EQ(row.keyIdRule, KeyIdRule::RawKey);
        auto const pk = generateKeyPair(row.type, seed).first;
        EXPECT_EQ(calcKeyID(row, pk.slice()), calcAccountID(pk));
    }
}

TEST(KeyForm, account_reference_is_the_prefix_and_the_key_id)
{
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    auto const id = calcKeyID(kKeyFormRowR, makeSlice(keyR));
    auto const reference = makeAccountReference(id);
    ASSERT_EQ(reference.size(), kAccountReferenceBytes);
    EXPECT_EQ(reference.size(), 21u);
    EXPECT_EQ(reference[0], 0xF1);
    EXPECT_EQ(strHex(reference), std::string{"F1"} + kRowRKeyIdOfRawKey);
    EXPECT_TRUE(isAccountReference(makeSlice(reference)));
    EXPECT_FALSE(isValidatorReference(makeSlice(reference)));
    EXPECT_EQ(accountReferenceKeyID(makeSlice(reference)), id);

    Blob const shortReference(reference.begin(), reference.end() - 1);
    Blob longReference = reference;
    longReference.push_back(0);
    Blob wrongPrefix = reference;
    wrongPrefix[0] = 0xF2;
    for (auto const& bad : {shortReference, longReference, wrongPrefix})
    {
        SCOPED_TRACE(strHex(bad));
        EXPECT_FALSE(isAccountReference(makeSlice(bad)));
    }
    EXPECT_FALSE(isAccountReference(Slice{}));
}

TEST(KeyForm, validator_reference_is_the_prefix_and_the_hash_of_the_key_form)
{
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    auto const formR = makeKeyForm(kKeyFormRowR, makeSlice(keyR));
    auto const reference = makeValidatorReference(makeSlice(formR));
    ASSERT_EQ(reference.size(), kValidatorReferenceBytes);
    EXPECT_EQ(reference.size(), 33u);
    EXPECT_EQ(reference[0], 0xF2);
    EXPECT_EQ(strHex(reference), kRowRValidatorReference);
    EXPECT_TRUE(isValidatorReference(makeSlice(reference)));
    EXPECT_FALSE(isAccountReference(makeSlice(reference)));
    EXPECT_EQ(validatorReferenceKeyHash(makeSlice(reference)), sha512Half(makeSlice(formR)));

    auto const keyF = keyFormTestKey(kKeyFormRowF.publicKeySize);
    auto const formF = makeKeyForm(kKeyFormRowF, makeSlice(keyF));
    EXPECT_EQ(strHex(makeValidatorReference(makeSlice(formF))), kRowFValidatorReference);

    Blob const shortReference(reference.begin(), reference.end() - 1);
    Blob longReference = reference;
    longReference.push_back(0);
    Blob wrongPrefix = reference;
    wrongPrefix[0] = 0xF1;
    for (auto const& bad : {shortReference, longReference, wrongPrefix})
    {
        SCOPED_TRACE(strHex(bad));
        EXPECT_FALSE(isValidatorReference(makeSlice(bad)));
    }
    EXPECT_FALSE(isValidatorReference(Slice{}));
}

TEST(KeyForm, the_dilithium_row_has_the_only_key_form)
{
    auto const* const dilithium = keyAlgorithm(KeyType::Dilithium);
    ASSERT_NE(dilithium, nullptr);
    for (unsigned type = 0; type != 256; ++type)
    {
        SCOPED_TRACE("type byte " + std::to_string(type));
        EXPECT_EQ(
            keyAlgorithmOfKeyFormType(static_cast<std::uint8_t>(type)),
            type == 0x02 ? dilithium : nullptr);
    }

    EXPECT_EQ(keyAlgorithmOfKeyForm(Slice{}), nullptr);

    auto const pk = generateKeyPair(KeyType::Secp256k1, generateSeed("masterpassphrase")).first;
    EXPECT_EQ(keyAlgorithmOfKeyForm(pk.slice()), nullptr);

    // A key form with the size and type byte of the Dilithium row, and one of a row that the
    // table does not have.
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    auto const formR = makeKeyForm(kKeyFormRowR, makeSlice(keyR));
    EXPECT_EQ(keyAlgorithmOfKeyForm(makeSlice(formR)), dilithium);
    auto const keyF = keyFormTestKey(kKeyFormRowF.publicKeySize);
    auto const formF = makeKeyForm(kKeyFormRowF, makeSlice(keyF));
    EXPECT_EQ(keyAlgorithmOfKeyForm(makeSlice(formF)), nullptr);

    // The prefix, the type byte 0 and a key of a row that has no key form.
    Blob zeroType{0xF0, 0x00};
    zeroType.insert(zeroType.end(), pk.slice().begin(), pk.slice().end());
    EXPECT_EQ(keyAlgorithmOfKeyForm(makeSlice(zeroType)), nullptr);

    // The prefix alone, and the prefix with a type byte.
    Blob const prefix{0xF0};
    EXPECT_EQ(keyAlgorithmOfKeyForm(makeSlice(prefix)), nullptr);
    Blob const prefixAndType{0xF0, 0x02};
    EXPECT_EQ(keyAlgorithmOfKeyForm(makeSlice(prefixAndType)), nullptr);
}

TEST(KeyForm, reference_is_not_a_public_key)
{
    auto const keyR = keyFormTestKey(kKeyFormRowR.publicKeySize);
    auto const formR = makeKeyForm(kKeyFormRowR, makeSlice(keyR));
    auto const account = makeAccountReference(calcKeyID(kKeyFormRowR, makeSlice(keyR)));
    auto const validator = makeValidatorReference(makeSlice(formR));

    for (auto const& bytes : {account, validator, formR})
    {
        SCOPED_TRACE(std::to_string(bytes.size()) + " bytes");
        EXPECT_EQ(keyAlgorithmOf(makeSlice(bytes)), nullptr);
        EXPECT_FALSE(publicKeyType(makeSlice(bytes)));
    }
}
