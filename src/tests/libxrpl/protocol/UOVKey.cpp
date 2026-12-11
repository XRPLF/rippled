#include <xrpl/protocol/UOVKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STParsedJSON.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/detail/UOVKeyCache.h>
#include <xrpl/protocol/detail/pqov.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/json_get_or_throw.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>
#include <xrpl/protocol_autogen/transactions/PublicKeySet.h>

#include <gtest/gtest.h>
#include <helpers/TxTest.h>
#include <helpers/UOVVectors.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <latch>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace xrpl;
using xrpl::test::kVectors;
using xrpl::test::kWalletVector;
using xrpl::test::UOVVector;

namespace {

Blob
unhex(std::string_view hex)
{
    auto blob = strUnHex(hex);
    if (!blob)
        Throw<std::invalid_argument>("bad hex in a UOV test vector");
    return *blob;
}

Blob
keyFormFromSeed(std::string_view seedHex)
{
    auto const seed = unhex(seedHex);
    auto keyForm = uov::publicKeyFromSeed(uov::ParameterSet::UovIp, makeSlice(seed));
    if (!keyForm)
        Throw<std::runtime_error>("uov::publicKeyFromSeed failed");
    return *keyForm;
}

std::string
sha256Hex(Slice const& bytes)
{
    Sha256Hasher h;
    h(bytes.data(), bytes.size());
    return strHex(static_cast<Sha256Hasher::result_type>(h));
}

Blob
bytesStartingWith(std::size_t size, std::uint8_t first)
{
    Blob b(size, 0xAB);
    b[0] = first;
    return b;
}

// The key form of the first vector, made once for the cases that share it.
Blob const&
firstVectorKeyForm()
{
    static Blob const kKeyForm = keyFormFromSeed(kVectors[0].seed);
    return kKeyForm;
}

// A key that no other test and no earlier run in this process has used, for
// the cases that read the process-wide key caches.
struct NewKey
{
    Blob seed;
    Blob keyForm;
};

NewKey
newKey()
{
    auto const secret = randomSecretKey();
    Blob seed(secret.data(), secret.data() + secret.size());
    auto keyForm = keyFormFromSeed(strHex(seed));
    return {.seed = std::move(seed), .keyForm = std::move(keyForm)};
}

// The expansion of `key`, as the check of a signature by the key returns it.
uov::ExpandedKey
expansionOf(NewKey const& key)
{
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    if (!signature)
        return {};
    return uov::verifyExpanded(
               uov::calcKeyHash(makeSlice(key.keyForm)),
               makeSlice(key.keyForm),
               makeSlice(message),
               makeSlice(*signature))
        .expanded;
}

// The key form of the wallet key, made once for the cases that share it.
Blob const&
walletKeyForm()
{
    static Blob const kKeyForm = keyFormFromSeed(kWalletVector.seed);
    return kKeyForm;
}

// The secp256k1 keys of the account that sends every transaction below.
std::pair<PublicKey, SecretKey> const&
senderKeys()
{
    static auto const kKeys = generateKeyPair(
        KeyType::Secp256k1, Seed{makeSlice(unhex("BE6A670A19B209E112146D0A7ED2AAD7"))});
    return kKeys;
}

// The amendments of `features` as the set that Rules is built from. Rules keeps
// a reference to its set, so the caller holds the result while it uses the Rules.
std::unordered_set<uint256, beast::Uhash<>>
amendmentSet(FeatureBitset features)
{
    std::unordered_set<uint256, beast::Uhash<>> set;
    foreachFeature(features, [&set](uint256 const& feature) { set.insert(feature); });
    return set;
}

// Rules with QuantumUOV as the only amendment. Rules keeps a reference to its
// presets, so they are static too.
Rules const&
uovRules()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets{featureQuantumUOV};
    static Rules const kRules{kPresets};
    return kRules;
}

// The fields of an AccountSet without a signature, as a free object that the
// caller adds signature fields to.
STObject
accountSetFields()
{
    return transactions::AccountSetBuilder{
        calcAccountID(senderKeys().first), 1u, STAmount{XRPAmount{10}}}
        .getSTObject();
}

// An AccountSet whose SigningPubKey is the account reference `reference` and
// whose signature is 135 zero bytes, which no key verifies.
STTx
referenceSigned(Blob const& reference)
{
    auto fields = accountSetFields();
    fields.setFieldVL(sfSigningPubKey, reference);
    fields.setFieldVL(sfTxnSignature, Blob(135, 0));
    return STTx{std::move(fields)};
}

// The transaction of `fields`, multi-signed by one UOV key alone: an empty
// SigningPubKey and one Signers entry that holds the key's account, its
// account reference and its signature.
STTx
multiSignedByKey(STObject fields, Blob const& seed, Blob const& keyForm)
{
    auto const account = uov::calcKeyID(makeSlice(keyForm));
    auto const reference = uov::makeAccountReference(account);
    fields.setFieldVL(sfSigningPubKey, Slice{});
    auto const data = buildMultiSigningData(fields, account, HashPrefix::TxMultiSign);
    auto const signature = uov::sign(uov::ParameterSet::UovIp, makeSlice(seed), data.slice());
    if (!signature)
        Throw<std::runtime_error>("uov::sign failed");

    auto signer = STObject::makeInnerObject(sfSigner);
    signer.setAccountID(sfAccount, account);
    signer.setFieldVL(sfSigningPubKey, reference);
    signer.setFieldVL(sfTxnSignature, *signature);
    STArray signers{sfSigners};
    signers.push_back(std::move(signer));
    fields.setFieldArray(sfSigners, signers);
    return STTx{std::move(fields)};
}

// What checkSign() gives under QuantumUOV: "Verified", "Deferred", or the
// error text.
std::string
signatureCheck(STTx const& tx, STTx::KeyLookup const& lookup = {})
{
    auto const result = tx.checkSign(uovRules(), lookup);
    if (!result)
        return result.error();
    return *result == STTx::SignatureCheck::Verified ? "Verified" : "Deferred";
}

// A lookup that fails, as a ledger that cannot be read does.
std::shared_ptr<STLedgerEntry const>
failingLookup(AccountID const&)
{
    Throw<std::runtime_error>("lookup failed");
}

// A PublishedKey ledger entry of `keyID` that holds the public key `rawKey`.
std::shared_ptr<STLedgerEntry const>
keyEntry(AccountID const& keyID, Slice const& rawKey)
{
    auto sle = std::make_shared<STLedgerEntry>(keylet::publishedKey(keyID));
    sle->setFieldU8(sfPublicKeyType, static_cast<std::uint8_t>(uov::ParameterSet::UovIp));
    sle->setFieldVL(sfPublicKeyData, rawKey);
    return sle;
}

// A lookup that gives, for every key id, the entry of that id with the key
// of `keyForm`.
STTx::KeyLookup
lookupOf(Blob const& keyForm)
{
    return [&keyForm](AccountID const& keyID) {
        return keyEntry(keyID, uov::rawKey(makeSlice(keyForm)));
    };
}

// The reader verifyLedgerKey() takes, for the entry that holds `keyForm`.
std::function<std::optional<uov::LedgerKey>()>
readerOf(Blob const& keyForm)
{
    return [&keyForm]() -> std::optional<uov::LedgerKey> {
        return uov::LedgerKey{
            .type = uov::ParameterSet::UovIp, .rawKey = uov::rawKey(makeSlice(keyForm))};
    };
}

// The SIMD pqov variant this host runs, the one uov::detail::implementationName()
// names; std::nullopt when the build has none the CPU supports.
struct SimdPqov
{
    std::string name;
    int (*keypair)(std::uint8_t*, std::uint8_t*, std::uint8_t const*);
    int (*expandSk)(std::uint8_t*, std::uint8_t const*);
    int (*sign)(std::uint8_t*, std::uint8_t const*, std::uint8_t const*, std::size_t);
    int (*expandPk)(std::uint8_t*, std::uint8_t const*);
    int (*verify)(std::uint8_t const*, std::size_t, std::uint8_t const*, std::uint8_t const*);
};

std::optional<SimdPqov>
simdPqov()
{
#if PQOV_HAVE_NEON
    return SimdPqov{
        .name = "neon",
        .keypair = pqov_uov_Ip_pkc_neon_generate_keypair_pkc,
        .expandSk = pqov_uov_Ip_pkc_neon_expand_sk,
        .sign = pqov_uov_Ip_pkc_neon_ov_sign,
        .expandPk = pqov_uov_Ip_pkc_neon_expand_pk,
        .verify = pqov_uov_Ip_pkc_neon_ov_verify,
    };
#elif PQOV_HAVE_AVX2
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("aes"))
    {
        return SimdPqov{
            .name = "avx2",
            .keypair = pqov_uov_Ip_pkc_avx2_generate_keypair_pkc,
            .expandSk = pqov_uov_Ip_pkc_avx2_expand_sk,
            .sign = pqov_uov_Ip_pkc_avx2_ov_sign,
            .expandPk = pqov_uov_Ip_pkc_avx2_expand_pk,
            .verify = pqov_uov_Ip_pkc_avx2_ov_verify,
        };
    }
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

// One case for each index of kVectors. The key forms are made once for the suite.
struct UOVKeyVectorTest : ::testing::TestWithParam<std::size_t>
{
    static inline std::array<Blob, std::size(kVectors)> keyForms;

    static void
    SetUpTestSuite()
    {
        for (std::size_t i = 0; i < keyForms.size(); ++i)
            keyForms[i] = keyFormFromSeed(kVectors[i].seed);
    }
};

}  // namespace

TEST(UOVKeyTest, thirty_three_bytes_by_first_byte)
{
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x02))), KeyType::Secp256k1);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x03))), KeyType::Secp256k1);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xED))), KeyType::Ed25519);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF2))), KeyType::UOV);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF0))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF1))), std::nullopt);
}

TEST(UOVKeyTest, account_reference_is_21_bytes_with_f1)
{
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF1))), KeyType::UOV);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF0))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF2))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(20, 0xF1))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(22, 0xF1))), std::nullopt);
}

TEST(UOVKeyTest, node_id_of_a_validator_reference)
{
    // calcNodeID of the 33 byte validator reference, the NodeID of a validator
    // whose master key is a uov key.
    constexpr std::array<std::string_view, 3> kNodeIDs = {
        "27E1E8F13554A9DD64CEB88E8A8FCEDC77C735D7",
        "C38915968A5657B0039BDDF17743C8EBA2C85C7C",
        "F933D879F36CFB884C363859EADC94668866D1A3",
    };
    static_assert(kNodeIDs.size() == std::size(kVectors));
    for (std::size_t i = 0; i < kNodeIDs.size(); ++i)
    {
        PublicKey const reference{makeSlice(unhex(kVectors[i].validatorReference))};
        EXPECT_EQ(strHex(calcNodeID(reference)), kNodeIDs[i]);
    }
}

TEST(UOVKeyTest, validator_master_key)
{
    auto const isMasterKey = [](Blob const& key, EnabledAlgorithms enabled) {
        return isKeyAllowed(makeSlice(key), KeyRole::ValidatorMaster, enabled);
    };
    auto const reference = bytesStartingWith(33, 0xF2);
    EXPECT_TRUE(isMasterKey(reference, EnabledAlgorithms::compiled()));
    EXPECT_FALSE(isMasterKey(reference, EnabledAlgorithms::alwaysEnabled()));
    EXPECT_FALSE(isMasterKey(bytesStartingWith(21, 0xF1), EnabledAlgorithms::compiled()));
    for (auto const& enabled : {EnabledAlgorithms::alwaysEnabled(), EnabledAlgorithms::compiled()})
    {
        EXPECT_TRUE(isMasterKey(bytesStartingWith(33, 0x02), enabled));
        EXPECT_TRUE(isMasterKey(bytesStartingWith(33, 0xED), enabled));
    }
}

TEST(UOVKeyTest, public_key_type_takes_the_rules)
{
    // Rules keeps a reference to its presets, so they outlive it.
    std::unordered_set<uint256, beast::Uhash<>> const none;
    Rules const off{none};

    auto const secp = derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    auto const ed = derivePublicKey(KeyType::Ed25519, randomSecretKey());

    // A classical key has its type under any rules. Neither uov reference is
    // an account key under any rules.
    for (auto const* rules : {&off, &uovRules()})
    {
        EXPECT_EQ(publicKeyType(secp.slice(), *rules), KeyType::Secp256k1);
        EXPECT_EQ(publicKeyType(ed.slice(), *rules), KeyType::Ed25519);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF2)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF1)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x05)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(Slice{}, *rules), std::nullopt);
    }
}

TEST(UOVKeyTest, account_id_of_type_and_raw_key)
{
    AccountID expected;
    ASSERT_TRUE(expected.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD"));
    EXPECT_EQ(
        uov::calcKeyID(uov::ParameterSet::UovIp, uov::rawKey(makeSlice(firstVectorKeyForm()))),
        expected);
}

TEST(UOVKeyTest, signing_key_account_id)
{
    // The two rules differ by QuantumUOV only.
    auto const onSet = amendmentSet(test::allFeatures());
    auto const offSet = amendmentSet(test::allFeatures() - featureQuantumUOV);
    Rules const off{offSet};
    Rules const on{onSet};

    auto const secp = derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    auto const ed = derivePublicKey(KeyType::Ed25519, randomSecretKey());
    Blob accountReference(uov::kAccountReferenceBytes, 0x11);
    accountReference[0] = uov::kAccountReferencePrefix;
    Blob validatorReference(uov::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = uov::kValidatorReferencePrefix;
    Blob const garbage(33, 0x05);

    for (auto const* rules : {&off, &on})
    {
        EXPECT_EQ(signingKeyAccountID(secp.slice(), *rules), calcAccountID(secp));
        EXPECT_EQ(signingKeyAccountID(ed.slice(), *rules), calcAccountID(ed));
        EXPECT_FALSE(signingKeyAccountID(makeSlice(validatorReference), *rules));
        EXPECT_FALSE(signingKeyAccountID(makeSlice(garbage), *rules));
        EXPECT_FALSE(signingKeyAccountID(Slice{}, *rules));
    }
    EXPECT_FALSE(signingKeyAccountID(makeSlice(accountReference), off));
    auto const accountID = signingKeyAccountID(makeSlice(accountReference), on);
    ASSERT_TRUE(accountID);
    EXPECT_EQ(strHex(*accountID), "1111111111111111111111111111111111111111");
}

TEST(UOVKeyTest, base58_public_key_is_never_a_uov_form)
{
    // A reference has no Base58 form: parseBase58 refuses both forms in both token types.
    Blob validatorReference(uov::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = uov::kValidatorReferencePrefix;
    Blob accountReference(uov::kAccountReferenceBytes, 0x11);
    accountReference[0] = uov::kAccountReferencePrefix;
    for (auto const type : {TokenType::NodePublic, TokenType::AccountPublic})
    {
        for (auto const& reference : {validatorReference, accountReference})
        {
            auto const text = encodeBase58Token(type, reference.data(), reference.size());
            EXPECT_FALSE(parseBase58<PublicKey>(type, text).has_value());
        }
    }
}

TEST(UOVKeyTest, json_public_key_is_never_a_uov_form)
{
    // json::getOrThrow<PublicKey> takes a classical key in hex or Base58, and no reference.
    auto const parse = [](std::string const& text) {
        json::Value v;
        v[sfPublicKey.getJsonName()] = text;
        return json::getOrThrow<PublicKey>(v, sfPublicKey);
    };
    auto const secp = derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    EXPECT_EQ(parse(strHex(secp)), secp);
    EXPECT_EQ(parse(toBase58(TokenType::AccountPublic, secp)), secp);

    Blob validatorReference(uov::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = uov::kValidatorReferencePrefix;
    Blob accountReference(uov::kAccountReferenceBytes, 0x11);
    accountReference[0] = uov::kAccountReferencePrefix;
    for (auto const& reference : {validatorReference, accountReference})
        EXPECT_THROW(parse(strHex(reference)), json::JsonTypeMismatchError);
}

TEST(UOVKeyTest, node_public_text_of_a_validator_reference)
{
    PublicKey const reference{makeSlice(unhex(kVectors[0].validatorReference))};
    auto const text = toNodePublicText(reference);
    EXPECT_EQ(text, kVectors[0].validatorReference);
    EXPECT_EQ(parseNodePublicText(text), reference);

    // The Base58 form of a reference, and an account reference, are not node keys.
    EXPECT_EQ(
        parseNodePublicText(
            encodeBase58Token(TokenType::NodePublic, reference.data(), reference.size())),
        std::nullopt);
    EXPECT_EQ(parseNodePublicText(std::string(kVectors[0].accountReference)), std::nullopt);

    // A secp256k1 key keeps its Base58 form, and its hex is not its text.
    auto const secp = derivePublicKey(
        KeyType::Secp256k1, generateSecretKey(KeyType::Secp256k1, generateSeed("uov")));
    EXPECT_EQ(parseNodePublicText(toNodePublicText(secp)), secp);
    EXPECT_EQ(parseNodePublicText(strHex(secp)), std::nullopt);
}

TEST(UOVKeyTest, key_form_is_not_a_public_key)
{
    auto keyForm = bytesStartingWith(46'593, 0xF0);
    keyForm[1] = 0x01;
    EXPECT_EQ(uov::keyFormParameterSet(makeSlice(keyForm)), uov::ParameterSet::UovIp);
    EXPECT_EQ(publicKeyType(makeSlice(keyForm)), std::nullopt);

    keyForm[1] = 0x02;
    EXPECT_EQ(uov::keyFormParameterSet(makeSlice(keyForm)), std::nullopt);

    keyForm[0] = 0xF1;
    keyForm[1] = 0x01;
    EXPECT_EQ(uov::keyFormParameterSet(makeSlice(keyForm)), std::nullopt);

    auto shortForm = bytesStartingWith(46'592, 0xF0);
    shortForm[1] = 0x01;
    EXPECT_EQ(uov::keyFormParameterSet(makeSlice(shortForm)), std::nullopt);
}

TEST_P(UOVKeyVectorTest, key_form_digest_and_ids)
{
    auto const& v = kVectors[GetParam()];
    auto const& keyForm = keyForms[GetParam()];

    ASSERT_EQ(keyForm.size(), 46593u);
    EXPECT_EQ(keyForm[0], 0xF0);
    EXPECT_EQ(keyForm[1], 0x01);
    EXPECT_EQ(sha256Hex(makeSlice(keyForm)), v.keyFormSha256);
    EXPECT_EQ(strHex(uov::calcKeyID(makeSlice(keyForm))), v.keyID);
    EXPECT_EQ(to_string(uov::calcKeyHash(makeSlice(keyForm))), v.keyHash);

    auto const accountReference = uov::makeAccountReference(uov::calcKeyID(makeSlice(keyForm)));
    EXPECT_EQ(strHex(accountReference), v.accountReference);
    EXPECT_EQ(strHex(uov::makeValidatorReference(makeSlice(keyForm))), v.validatorReference);
    EXPECT_EQ(strHex(validatorReferenceKey(makeSlice(keyForm))), v.validatorReference);

    PublicKey const reference{makeSlice(accountReference)};
    EXPECT_EQ(publicKeyType(reference), KeyType::UOV);
    EXPECT_EQ(strHex(calcAccountID(reference)), v.keyID);
}

TEST_P(UOVKeyVectorTest, pqov_signature_verifies)
{
    auto const& v = kVectors[GetParam()];
    auto const& keyForm = keyForms[GetParam()];

    EXPECT_EQ(
        uov::verify(makeSlice(keyForm), makeSlice(unhex(v.message)), makeSlice(unhex(v.signature))),
        uov::Verdict::Valid);
}

TEST_P(UOVKeyVectorTest, tampered_signature_refused)
{
    auto const& v = kVectors[GetParam()];
    auto const& keyForm = keyForms[GetParam()];
    auto signature = unhex(v.signature);
    signature[7] ^= 0x01;

    EXPECT_EQ(
        uov::verify(makeSlice(keyForm), makeSlice(unhex(v.message)), makeSlice(signature)),
        uov::Verdict::Invalid);
}

INSTANTIATE_TEST_SUITE_P(
    UOV,
    UOVKeyVectorTest,
    ::testing::Range<std::size_t>(0, std::size(kVectors)));

TEST(UOVKeyTest, signature_from_seed_verifies)
{
    auto const seed = unhex(kVectors[0].seed);
    auto const message = unhex(kVectors[0].message);
    auto const signature = uov::sign(uov::ParameterSet::UovIp, makeSlice(seed), makeSlice(message));

    ASSERT_TRUE(signature.has_value());
    EXPECT_EQ(signature->size(), 135u);
    EXPECT_EQ(
        uov::verify(
            makeSlice(keyFormFromSeed(kVectors[0].seed)),
            makeSlice(message),
            makeSlice(*signature)),
        uov::Verdict::Valid);
}

TEST(UOVKeyTest, reference_verifies_no_signature)
{
    auto const keyForm = makeSlice(firstVectorKeyForm());
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);
    ASSERT_EQ(uov::verify(keyForm, makeSlice(message), makeSlice(signature)), uov::Verdict::Valid);

    // The signature of the key form is not one that either reference of the
    // key verifies: verify() and verifyDigest() have no uov operation.
    PublicKey const validatorReference{makeSlice(unhex(kVectors[0].validatorReference))};
    PublicKey const accountReference{makeSlice(unhex(kVectors[0].accountReference))};
    EXPECT_FALSE(verify(validatorReference, makeSlice(message), makeSlice(signature)));
    EXPECT_FALSE(verify(accountReference, makeSlice(message), makeSlice(signature)));

    auto const digest = sha512Half(makeSlice(message));
    EXPECT_FALSE(verifyDigest(validatorReference, digest, makeSlice(signature)));
    EXPECT_FALSE(verifyDigest(accountReference, digest, makeSlice(signature)));
}

TEST(UOVKeyTest, account_reference_signs_with_the_seed)
{
    auto const seed = unhex(kVectors[0].seed);
    auto const message = unhex(kVectors[0].message);
    PublicKey const accountReference{makeSlice(unhex(kVectors[0].accountReference))};
    SecretKey const secretKey{makeSlice(seed)};

    auto const signature = sign(accountReference, secretKey, makeSlice(message));
    EXPECT_EQ(signature.size(), 135u);
    EXPECT_EQ(
        uov::verify(makeSlice(firstVectorKeyForm()), makeSlice(message), signature),
        uov::Verdict::Valid);
}

TEST(UOVKeyTest, signature_of_another_key_refused)
{
    EXPECT_EQ(
        uov::verify(
            makeSlice(keyFormFromSeed(kVectors[1].seed)),
            makeSlice(unhex(kVectors[0].message)),
            makeSlice(unhex(kVectors[0].signature))),
        uov::Verdict::Invalid);
}

TEST(UOVKeyTest, signature_of_another_size_refused)
{
    auto const& keyForm = firstVectorKeyForm();
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);

    Blob const shortSignature(signature.begin(), signature.end() - 1);
    EXPECT_EQ(
        uov::verify(makeSlice(keyForm), makeSlice(message), makeSlice(shortSignature)),
        uov::Verdict::Invalid);

    // The first 135 bytes are the signature of the message.
    auto longSignature = signature;
    longSignature.push_back(0);
    EXPECT_EQ(
        uov::verify(makeSlice(keyForm), makeSlice(message), makeSlice(longSignature)),
        uov::Verdict::Invalid);
}

TEST(UOVKeyCacheTest, held_expansion_outlives_its_cache_entry)
{
    uov::detail::KeyCache<int> cache(2);
    auto held = cache.insert(1, std::make_shared<std::vector<std::uint8_t> const>(1, 0xA));
    std::weak_ptr<std::vector<std::uint8_t> const> notHeld;
    {
        auto const expansion = std::make_shared<std::vector<std::uint8_t> const>(1, 0xB);
        notHeld = expansion;
        cache.insert(2, expansion);
    }
    EXPECT_FALSE(notHeld.expired());

    // Two more entries push out both. The entry that a caller holds stays whole, and the
    // other one is freed.
    cache.insert(3, std::make_shared<std::vector<std::uint8_t> const>(1, 0xC));
    cache.insert(4, std::make_shared<std::vector<std::uint8_t> const>(1, 0xD));
    EXPECT_FALSE(cache.contains(1));
    EXPECT_FALSE(cache.contains(2));
    ASSERT_NE(held, nullptr);
    EXPECT_EQ(*held, std::vector<std::uint8_t>(1, 0xA));
    EXPECT_TRUE(notHeld.expired());
}

TEST(UOVKeyCacheTest, refused_signature_caches_no_key)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};

    EXPECT_EQ(
        uov::verify(makeSlice(key.keyForm), makeSlice(message), makeSlice(Blob(135, 0))),
        uov::Verdict::Invalid);
    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(Blob(135, 0)),
            readerOf(key.keyForm)),
        uov::Verdict::Invalid);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, key_of_no_ledger_entry_is_not_cached)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_EQ(
        uov::verify(makeSlice(key.keyForm), makeSlice(message), makeSlice(*signature)),
        uov::Verdict::Valid);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, ledger_key_is_cached_once_it_verifies)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(*signature),
            readerOf(key.keyForm)),
        uov::Verdict::Valid);
    EXPECT_TRUE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, other_keys_do_not_push_out_a_ledger_key)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    ASSERT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(*signature),
            readerOf(key.keyForm)),
        uov::Verdict::Valid);

    // More keys than the account key cache holds (64 keys), as junk KeySignatures and
    // untrusted manifests bring them: keys of no ledger entry, signatures that do not verify.
    for (int i = 0; i < 65; ++i)
    {
        auto const junk = newKey();
        SCOPED_TRACE(strHex(junk.seed));
        EXPECT_EQ(
            uov::verify(makeSlice(junk.keyForm), makeSlice(message), makeSlice(Blob(135, 0))),
            uov::Verdict::Invalid);
    }

    EXPECT_TRUE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, not_a_key_form)
{
    auto const expansion = std::make_shared<std::vector<std::uint8_t> const>(1, 0xA);
    EXPECT_EQ(
        uov::retainExpandedKey(makeSlice(bytesStartingWith(46'593, 0xF1)), expansion), nullptr);
}

TEST(UOVKeyTest, family_seed_gives_its_sha512_half)
{
    // The family seed of "masterpassphrase"; the expected value is the first
    // 32 bytes of SHA-512 of its 16 bytes, from Python's hashlib.
    Seed const seed{makeSlice(unhex("DEDCE9CE67B451D852FD4E846FCDE31C"))};

    EXPECT_EQ(
        to_string(uov::seedFromFamilySeed(seed)),
        "93D09224D09221B8845E7A9772E0D6259CD01029C557CD95978CC674E0192B25");
}

TEST(UOVKeyTest, key_type_functions_take_uov)
{
    // The 32 byte seed of the first vector gives its account reference.
    auto const vectorSeed = unhex(kVectors[0].seed);
    EXPECT_EQ(
        strHex(derivePublicKey(KeyType::UOV, SecretKey{makeSlice(vectorSeed)})),
        "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD");

    // The family seed of "masterpassphrase" and the first 32 bytes of SHA-512
    // of its 16 bytes, from Python's hashlib.
    Seed const seed{makeSlice(unhex("DEDCE9CE67B451D852FD4E846FCDE31C"))};
    auto const secret = generateSecretKey(KeyType::UOV, seed);
    EXPECT_EQ(
        strHex(Slice{secret.data(), secret.size()}),
        "93D09224D09221B8845E7A9772E0D6259CD01029C557CD95978CC674E0192B25");

    auto const random = randomKeyPair(KeyType::UOV).first;
    EXPECT_EQ(random.size(), 21u);
    EXPECT_EQ(random.data()[0], 0xF1);
}

TEST(UOVKeyImplementationTest, portable_matches_simd)
{
    auto const simd = simdPqov();
    if (!simd)
        GTEST_SKIP() << "no SIMD pqov variant on this host";
    EXPECT_EQ(std::string(uov::detail::implementationName()), simd->name);

    auto const seed = unhex(kVectors[2].seed);
    auto const message = unhex(kVectors[2].message);
    std::vector<std::uint8_t> portableCpk(46'591);
    std::vector<std::uint8_t> simdCpk(46'591);
    std::vector<std::uint8_t> sk(278'087);
    ASSERT_EQ(
        pqov_uov_Ip_pkc_ref_generate_keypair_pkc(portableCpk.data(), sk.data(), seed.data()), 0);
    ASSERT_EQ(simd->keypair(simdCpk.data(), sk.data(), seed.data()), 0);
    EXPECT_EQ(portableCpk, simdCpk);

    std::vector<std::uint8_t> portablePk(321'300);
    std::vector<std::uint8_t> simdPk(321'300);
    ASSERT_EQ(pqov_uov_Ip_pkc_ref_expand_pk(portablePk.data(), portableCpk.data()), 0);
    ASSERT_EQ(simd->expandPk(simdPk.data(), simdCpk.data()), 0);
    EXPECT_EQ(portablePk, simdPk);

    std::vector<std::uint8_t> portableSig(135);
    ASSERT_EQ(pqov_uov_Ip_pkc_ref_expand_sk(sk.data(), seed.data()), 0);
    ASSERT_EQ(
        pqov_uov_Ip_pkc_ref_ov_sign(portableSig.data(), sk.data(), message.data(), message.size()),
        0);
    EXPECT_EQ(simd->verify(message.data(), message.size(), portableSig.data(), simdPk.data()), 0);

    std::vector<std::uint8_t> simdSig(135);
    ASSERT_EQ(simd->expandSk(sk.data(), seed.data()), 0);
    ASSERT_EQ(simd->sign(simdSig.data(), sk.data(), message.data(), message.size()), 0);
    EXPECT_EQ(
        pqov_uov_Ip_pkc_ref_ov_verify(
            message.data(), message.size(), simdSig.data(), portablePk.data()),
        0);
}

TEST(UOVKeyImplementationTest, portable_and_simd_refuse_a_changed_signature)
{
    auto const simd = simdPqov();
    if (!simd)
        GTEST_SKIP() << "no SIMD pqov variant on this host";

    auto const keyForm = keyFormFromSeed(kVectors[2].seed);
    auto const message = unhex(kVectors[2].message);
    auto const signature = unhex(kVectors[2].signature);
    std::vector<std::uint8_t> portablePk(321'300);
    std::vector<std::uint8_t> simdPk(321'300);
    ASSERT_EQ(pqov_uov_Ip_pkc_ref_expand_pk(portablePk.data(), keyForm.data() + 2), 0);
    ASSERT_EQ(simd->expandPk(simdPk.data(), keyForm.data() + 2), 0);

    auto const portableVerify = [&](Blob const& sig) {
        return pqov_uov_Ip_pkc_ref_ov_verify(
            message.data(), message.size(), sig.data(), portablePk.data());
    };
    auto const simdVerify = [&](Blob const& sig) {
        return simd->verify(message.data(), message.size(), sig.data(), simdPk.data());
    };
    EXPECT_EQ(portableVerify(signature), 0);
    EXPECT_EQ(simdVerify(signature), 0);

    // The first byte, one in the middle, and the last byte, in the salt.
    for (std::size_t const at : {0u, 67u, 134u})
    {
        SCOPED_TRACE(at);
        auto changed = signature;
        changed[at] ^= 0x01;
        EXPECT_NE(portableVerify(changed), 0);
        EXPECT_NE(simdVerify(changed), 0);
    }
}

TEST(UOVKeyTest, form_predicates)
{
    auto keyForm = bytesStartingWith(46'593, 0xF0);
    keyForm[1] = 0x01;
    EXPECT_TRUE(uov::isKeyForm(makeSlice(keyForm)));
    keyForm[1] = 0x02;
    EXPECT_FALSE(uov::isKeyForm(makeSlice(keyForm)));
    keyForm[0] = 0xF1;
    keyForm[1] = 0x01;
    EXPECT_FALSE(uov::isKeyForm(makeSlice(keyForm)));
    auto shortForm = bytesStartingWith(46'592, 0xF0);
    shortForm[1] = 0x01;
    EXPECT_FALSE(uov::isKeyForm(makeSlice(shortForm)));

    // Fewer bytes than the prefix and the type byte.
    Blob const prefixOnly{0xF0};
    EXPECT_EQ(uov::keyFormParameterSet(Slice{}), std::nullopt);
    EXPECT_EQ(uov::keyFormParameterSet(makeSlice(prefixOnly)), std::nullopt);
    EXPECT_FALSE(uov::isKeyForm(Slice{}));
    EXPECT_FALSE(uov::isKeyForm(makeSlice(prefixOnly)));

    EXPECT_TRUE(uov::isAccountReference(makeSlice(bytesStartingWith(21, 0xF1))));
    EXPECT_FALSE(uov::isAccountReference(makeSlice(bytesStartingWith(21, 0xF0))));
    EXPECT_FALSE(uov::isAccountReference(makeSlice(bytesStartingWith(20, 0xF1))));
    EXPECT_FALSE(uov::isAccountReference(makeSlice(bytesStartingWith(22, 0xF1))));
    EXPECT_FALSE(uov::isAccountReference(makeSlice(bytesStartingWith(33, 0xF2))));

    EXPECT_TRUE(uov::isValidatorReference(makeSlice(bytesStartingWith(33, 0xF2))));
    EXPECT_FALSE(uov::isValidatorReference(makeSlice(bytesStartingWith(33, 0xF1))));
    EXPECT_FALSE(uov::isValidatorReference(makeSlice(bytesStartingWith(32, 0xF2))));
    EXPECT_FALSE(uov::isValidatorReference(makeSlice(bytesStartingWith(34, 0xF2))));
    EXPECT_FALSE(uov::isValidatorReference(makeSlice(bytesStartingWith(21, 0xF1))));
}

TEST(UOVKeyTest, sizes_of_ov_ip)
{
    EXPECT_EQ(uov::publicKeyBytes(uov::ParameterSet::UovIp), 46'591u);
    EXPECT_EQ(uov::signatureBytes(uov::ParameterSet::UovIp), 135u);
}

TEST(UOVKeyTest, sizes_of_an_unknown_type)
{
    // No key type has the byte 0x02. The size functions give 0 for it.
    auto const unknown = static_cast<uov::ParameterSet>(0x02);
    EXPECT_EQ(uov::publicKeyBytes(unknown), 0u);
    EXPECT_EQ(uov::signatureBytes(unknown), 0u);
}

TEST(UOVKeyTest, key_type_text)
{
    EXPECT_STREQ(to_string(KeyType::UOV), "uov");
    // A value that names no key type.
    EXPECT_STREQ(to_string(static_cast<KeyType>(99)), "INVALID");
}

TEST(UOVKeyTest, seed_of_another_size_or_type)
{
    auto const message = unhex(kVectors[0].message);

    // A seed has 32 bytes: one byte fewer and one byte more make no key.
    Blob const shortSeed(31, 0);
    Blob const longSeed(33, 0);
    EXPECT_FALSE(
        uov::publicKeyFromSeed(uov::ParameterSet::UovIp, makeSlice(shortSeed)).has_value());
    EXPECT_FALSE(
        uov::sign(uov::ParameterSet::UovIp, makeSlice(shortSeed), makeSlice(message)).has_value());
    EXPECT_EQ(uov::expandSecretKey(uov::ParameterSet::UovIp, makeSlice(longSeed)).get(), nullptr);

    // A seed of the right size makes no key of a type that does not exist.
    auto const unknown = static_cast<uov::ParameterSet>(0x02);
    auto const seed = unhex(kVectors[0].seed);
    EXPECT_FALSE(uov::publicKeyFromSeed(unknown, makeSlice(seed)).has_value());
    EXPECT_FALSE(uov::sign(unknown, makeSlice(seed), makeSlice(message)).has_value());
    EXPECT_EQ(uov::expandSecretKey(unknown, makeSlice(seed)).get(), nullptr);
}

TEST(UOVKeyTest, verify_expanded)
{
    auto const& keyForm = firstVectorKeyForm();
    auto const keyHash = uov::calcKeyHash(makeSlice(keyForm));
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);

    auto const verified =
        uov::verifyExpanded(keyHash, makeSlice(keyForm), makeSlice(message), makeSlice(signature));
    EXPECT_EQ(verified.verdict, uov::Verdict::Valid);
    ASSERT_NE(verified.expanded, nullptr);
    EXPECT_EQ(verified.expanded->size(), 321'300u);

    // A signature that is one byte short, and one with a changed byte.
    Blob const shortSignature(signature.begin(), signature.end() - 1);
    auto const tooShort = uov::verifyExpanded(
        keyHash, makeSlice(keyForm), makeSlice(message), makeSlice(shortSignature));
    EXPECT_EQ(tooShort.verdict, uov::Verdict::Invalid);
    EXPECT_EQ(tooShort.expanded, nullptr);
    auto changed = signature;
    changed[7] ^= 0x01;
    auto const tampered =
        uov::verifyExpanded(keyHash, makeSlice(keyForm), makeSlice(message), makeSlice(changed));
    EXPECT_EQ(tampered.verdict, uov::Verdict::Invalid);
    EXPECT_EQ(tampered.expanded, nullptr);

    // Bytes that are not a key form verify nothing.
    auto const notAKeyForm = bytesStartingWith(46'593, 0xF1);
    auto const noKey = uov::verifyExpanded(
        uov::calcKeyHash(makeSlice(notAKeyForm)),
        makeSlice(notAKeyForm),
        makeSlice(message),
        makeSlice(signature));
    EXPECT_EQ(noKey.verdict, uov::Verdict::Invalid);
    EXPECT_EQ(noKey.expanded, nullptr);
    EXPECT_EQ(
        uov::verify(makeSlice(notAKeyForm), makeSlice(message), makeSlice(signature)),
        uov::Verdict::Invalid);
}

TEST(UOVKeyCacheTest, ledger_key_refuses_a_bad_form_or_size)
{
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);

    auto const notAKeyForm = bytesStartingWith(46'593, 0xF1);
    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(notAKeyForm)),
            makeSlice(message),
            makeSlice(signature),
            readerOf(notAKeyForm)),
        uov::Verdict::Invalid);

    Blob const shortSignature(signature.begin(), signature.end() - 1);
    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(firstVectorKeyForm())),
            makeSlice(message),
            makeSlice(shortSignature),
            readerOf(firstVectorKeyForm())),
        uov::Verdict::Invalid);
}

TEST(UOVKeyCacheTest, cached_ledger_key_refuses_a_changed_signature)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(*signature),
            readerOf(key.keyForm)),
        uov::Verdict::Valid);

    // The key is cached now. A changed signature still fails, and the key stays cached.
    auto changed = *signature;
    changed[7] ^= 0x01;
    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(changed),
            readerOf(key.keyForm)),
        uov::Verdict::Invalid);
    EXPECT_TRUE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, cached_ledger_key_refuses_a_signature_of_another_size)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    auto const keyID = uov::calcKeyID(makeSlice(key.keyForm));
    EXPECT_EQ(
        uov::verifyLedgerKey(
            keyID, makeSlice(message), makeSlice(*signature), readerOf(key.keyForm)),
        uov::Verdict::Valid);

    // The key is cached now. The first 135 bytes are the signature of the message.
    auto longSignature = *signature;
    longSignature.push_back(0);
    EXPECT_EQ(
        uov::verifyLedgerKey(
            keyID, makeSlice(message), makeSlice(longSignature), readerOf(key.keyForm)),
        uov::Verdict::Invalid);
}

TEST(UOVKeyCacheTest, cached_ledger_key_is_not_read_again)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    auto const keyID = uov::calcKeyID(makeSlice(key.keyForm));
    ASSERT_EQ(
        uov::verifyLedgerKey(
            keyID, makeSlice(message), makeSlice(*signature), readerOf(key.keyForm)),
        uov::Verdict::Valid);

    bool read = false;
    EXPECT_EQ(
        uov::verifyLedgerKey(
            keyID,
            makeSlice(message),
            makeSlice(*signature),
            [&read]() -> std::optional<uov::LedgerKey> {
                read = true;
                return std::nullopt;
            }),
        uov::Verdict::Valid);
    EXPECT_FALSE(read);
}

TEST(UOVKeyCacheTest, ledger_key_with_no_entry_gives_no_verdict)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_EQ(
        uov::verifyLedgerKey(
            uov::calcKeyID(makeSlice(key.keyForm)),
            makeSlice(message),
            makeSlice(*signature),
            []() -> std::optional<uov::LedgerKey> { return std::nullopt; }),
        std::nullopt);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, not_a_key_form_is_never_cached)
{
    EXPECT_FALSE(uov::detail::isExpansionCached(Slice{}));
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(bytesStartingWith(46'593, 0xF1))));
}

TEST(UOVKeyCacheTest, retained_entry_ends_with_its_holder)
{
    auto const first = newKey();
    auto const second = newKey();
    SCOPED_TRACE(strHex(first.seed));
    SCOPED_TRACE(strHex(second.seed));

    // The first holder lets go, then a second key is retained.
    auto firstHeld = uov::retainExpandedKey(makeSlice(first.keyForm), expansionOf(first));
    ASSERT_NE(firstHeld, nullptr);
    firstHeld.reset();
    auto secondHeld = uov::retainExpandedKey(makeSlice(second.keyForm), expansionOf(second));
    ASSERT_NE(secondHeld, nullptr);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(first.keyForm)));
    EXPECT_TRUE(uov::detail::isExpansionCached(makeSlice(second.keyForm)));

    // The second holder lets go, and no other key is retained after it.
    secondHeld.reset();
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(second.keyForm)));

    // A key whose entry ended is held again.
    auto const again = uov::retainExpandedKey(makeSlice(second.keyForm), expansionOf(second));
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(again->size(), 321'300u);
}

TEST(UOVKeyCacheTest, concurrent_retains_share_one_expansion)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    constexpr std::size_t kThreads = 8;

    // Each thread gives an expansion object of its own.
    auto const expansion = expansionOf(key);
    ASSERT_NE(expansion, nullptr);
    std::array<uov::ExpandedKey, kThreads> results;
    {
        std::latch start(1);
        std::vector<std::jthread> threads;
        for (auto& result : results)
        {
            threads.emplace_back([&start, &result, &key, &expansion] {
                auto const own = std::make_shared<std::vector<std::uint8_t> const>(*expansion);
                start.wait();
                result = uov::retainExpandedKey(makeSlice(key.keyForm), own);
            });
        }
        start.count_down();
    }

    // One key has one expansion, and every holder shares it.
    ASSERT_NE(results[0], nullptr);
    for (auto const& result : results)
        EXPECT_EQ(result.get(), results[0].get());

    // One holder keeps the entry.
    for (std::size_t i = 1; i < kThreads; ++i)
        results[i].reset();
    EXPECT_TRUE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, concurrent_first_use_of_a_ledger_key_expands_once)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    constexpr std::size_t kThreads = 8;
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    auto const before = uov::detail::expansionCount();
    auto const keyID = uov::calcKeyID(makeSlice(key.keyForm));
    std::array<uov::Verdict, kThreads> results{};
    results.fill(uov::Verdict::Unchecked);
    {
        std::latch start(1);
        std::vector<std::jthread> threads;
        for (auto& result : results)
        {
            threads.emplace_back([&start, &result, &keyID, &key, &message, &signature] {
                start.wait();
                result =
                    uov::verifyLedgerKey(
                        keyID, makeSlice(message), makeSlice(*signature), readerOf(key.keyForm))
                        .value_or(uov::Verdict::Unchecked);
            });
        }
        start.count_down();
    }

    for (auto const result : results)
        EXPECT_EQ(result, uov::Verdict::Valid);
    EXPECT_EQ(uov::detail::expansionCount() - before, 1u);
}

TEST(UOVKeyCacheTest, key_of_another_id_is_refused)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    // The ids of the first vector name another key than `key`.
    AccountID otherKeyID;
    ASSERT_TRUE(otherKeyID.parseHex(kVectors[0].keyID));
    uint256 otherKeyHash;
    ASSERT_TRUE(otherKeyHash.parseHex(kVectors[0].keyHash));

    EXPECT_EQ(
        uov::verifyLedgerKey(
            otherKeyID, makeSlice(message), makeSlice(*signature), readerOf(key.keyForm)),
        uov::Verdict::Invalid);
    EXPECT_EQ(
        uov::verifyManifestKey(
            otherKeyHash, makeSlice(key.keyForm), makeSlice(message), makeSlice(*signature)),
        uov::Verdict::Invalid);
    auto const expanded = uov::verifyExpanded(
        otherKeyHash, makeSlice(key.keyForm), makeSlice(message), makeSlice(*signature));
    EXPECT_EQ(expanded.verdict, uov::Verdict::Invalid);
    EXPECT_EQ(expanded.expanded, nullptr);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, verify_expanded_refuses_a_key_form_of_another_held_hash)
{
    auto const held = newKey();
    auto const other = newKey();
    SCOPED_TRACE(strHex(held.seed));
    SCOPED_TRACE(strHex(other.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(held.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    auto const expansion = uov::retainExpandedKey(makeSlice(held.keyForm), expansionOf(held));
    ASSERT_NE(expansion, nullptr);

    // The signature is by the held key, and the key form is of another key.
    auto const verified = uov::verifyExpanded(
        uov::calcKeyHash(makeSlice(held.keyForm)),
        makeSlice(other.keyForm),
        makeSlice(message),
        makeSlice(*signature));
    EXPECT_EQ(verified.verdict, uov::Verdict::Invalid);
    EXPECT_EQ(verified.expanded, nullptr);
}

TEST(UOVKeyCacheTest, manifest_key_verifies_by_its_hash_and_is_not_cached)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_EQ(
        uov::verifyManifestKey(
            uov::calcKeyHash(makeSlice(key.keyForm)),
            makeSlice(key.keyForm),
            makeSlice(message),
            makeSlice(*signature)),
        uov::Verdict::Valid);
    EXPECT_FALSE(uov::detail::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVKeyCacheTest, manifest_key_refuses_a_bad_form_or_size)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature =
        uov::sign(uov::ParameterSet::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    auto const notAKeyForm = bytesStartingWith(46'593, 0xF1);
    EXPECT_EQ(
        uov::verifyManifestKey(
            uov::calcKeyHash(makeSlice(notAKeyForm)),
            makeSlice(notAKeyForm),
            makeSlice(message),
            makeSlice(*signature)),
        uov::Verdict::Invalid);

    // The first 135 bytes are the signature of the message.
    auto longSignature = *signature;
    longSignature.push_back(0);
    EXPECT_EQ(
        uov::verifyManifestKey(
            uov::calcKeyHash(makeSlice(key.keyForm)),
            makeSlice(key.keyForm),
            makeSlice(message),
            makeSlice(longSignature)),
        uov::Verdict::Invalid);
}

TEST(UOVKeyCacheTest, key_cache_keeps_the_first_expansion_and_its_capacity)
{
    uov::detail::KeyCache<int> cache(2);
    auto const a = std::make_shared<std::vector<std::uint8_t> const>(1, 0xA);
    auto const b = std::make_shared<std::vector<std::uint8_t> const>(1, 0xB);

    // A second expansion for an id does not replace the first.
    EXPECT_EQ(cache.insert(1, a).get(), a.get());
    EXPECT_EQ(cache.insert(1, b).get(), a.get());
    EXPECT_EQ(cache.find(1).get(), a.get());

    // The third entry pushes out the least recently used one.
    EXPECT_EQ(cache.insert(2, b).get(), b.get());
    EXPECT_EQ(cache.insert(3, b).get(), b.get());
    EXPECT_FALSE(cache.contains(1));
    EXPECT_TRUE(cache.contains(2));
    EXPECT_TRUE(cache.contains(3));
    EXPECT_EQ(cache.find(1), nullptr);
}

TEST(UOVKeyTest, sttx_unresolved_reference)
{
    // A key that no case verified, so no cache holds its expansion.
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    auto const tx =
        referenceSigned(uov::makeAccountReference(uov::calcKeyID(makeSlice(key.keyForm))));

    // With no lookup, or a lookup that holds no entry for the reference,
    // the signature is left for a later check.
    EXPECT_EQ(signatureCheck(tx), "Deferred");
    EXPECT_EQ(signatureCheck(tx, [](AccountID const&) { return nullptr; }), "Deferred");
}

TEST(UOVKeyTest, sttx_reference_to_another_key)
{
    auto const tx = referenceSigned(unhex(kVectors[1].accountReference));

    // The lookup answers with an entry that holds the key of another key id.
    EXPECT_EQ(signatureCheck(tx, lookupOf(firstVectorKeyForm())), "Invalid signature.");

    // The lookup answers with an entry whose key has the wrong size.
    Blob const shortKey(21, 0xF1);
    EXPECT_EQ(
        signatureCheck(
            tx, [&shortKey](AccountID const& id) { return keyEntry(id, makeSlice(shortKey)); }),
        "Invalid signature.");
}

TEST(UOVKeyTest, sttx_reference_to_an_entry_of_an_unknown_type)
{
    // A key that no case verified, so no cache holds its expansion and the lookup is used.
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    auto const tx =
        referenceSigned(uov::makeAccountReference(uov::calcKeyID(makeSlice(key.keyForm))));

    // The signature is not left for a later check, as it is when the lookup holds no entry.
    EXPECT_EQ(
        signatureCheck(
            tx,
            [&key](AccountID const& id) {
                auto sle = std::make_shared<STLedgerEntry>(keylet::publishedKey(id));
                sle->setFieldU8(sfPublicKeyType, 0xFF);
                sle->setFieldVL(sfPublicKeyData, uov::rawKey(makeSlice(key.keyForm)));
                return sle;
            }),
        "Invalid signature.");
}

TEST(UOVKeyTest, sttx_lookup_failure_is_a_bad_signature)
{
    EXPECT_EQ(
        signatureCheck(referenceSigned(unhex(kVectors[1].accountReference)), failingLookup),
        "Invalid signature.");
}

TEST(UOVKeyTest, sttx_multi_signer_reference_errors)
{
    // No other case verifies with the wallet key, and the lookup that gives
    // it comes last here: until then no cache holds its expansion.
    auto const tx =
        multiSignedByKey(accountSetFields(), unhex(kWalletVector.seed), walletKeyForm());

    EXPECT_EQ(signatureCheck(tx), "Deferred");
    EXPECT_EQ(
        signatureCheck(tx, failingLookup),
        "Invalid signature on account rH8jjCiBBEQ3ud1ZM1gQRHgscKZWqKWmi7: lookup failed.");
    EXPECT_EQ(signatureCheck(tx, lookupOf(walletKeyForm())), "Verified");
}

TEST(UOVKeyTest, sttx_published_key_resolves_only_its_own_id)
{
    // A PublicKeySet that publishes the key of the first vector, and that
    // another key signs: a key that no case verified, so no cache holds its
    // expansion.
    auto const signer = newKey();
    SCOPED_TRACE(strHex(signer.seed));
    auto const tx = multiSignedByKey(
        transactions::PublicKeySetBuilder{
            calcAccountID(senderKeys().first), 1u, STAmount{XRPAmount{10}}}
            .setKeyForm(makeSlice(firstVectorKeyForm()))
            .getSTObject(),
        signer.seed,
        signer.keyForm);

    // The published key does not stand in for the signer's key: with no
    // lookup the signer's signature is not verified.
    EXPECT_EQ(signatureCheck(tx), "Deferred");

    // The signer's reference goes to the caller's lookup.
    EXPECT_EQ(signatureCheck(tx, lookupOf(signer.keyForm)), "Verified");
}

TEST(UOVKeyTest, published_key_id_of_each_constructor)
{
    AccountID expected;
    ASSERT_TRUE(expected.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD"));
    auto const account = calcAccountID(senderKeys().first);

    auto fields = transactions::PublicKeySetBuilder{account, 1u, STAmount{XRPAmount{10}}}
                      .setKeyForm(makeSlice(firstVectorKeyForm()))
                      .getSTObject();
    fields.setFieldVL(sfSigningPubKey, Slice{});

    STTx const fromObject{STObject{fields}};
    EXPECT_EQ(fromObject.publishedKeyID(), expected);

    Serializer serialized;
    fields.add(serialized);
    SerialIter sit{serialized.slice()};
    STTx const fromBytes{sit};
    EXPECT_EQ(fromBytes.publishedKeyID(), expected);

    STParsedJSONObject parsed{"tx_json", fields.getJson(JsonOptions::Values::None)};
    ASSERT_TRUE(parsed.object.has_value());
    STTx const fromJson{std::move(*parsed.object)};
    EXPECT_EQ(fromJson.publishedKeyID(), expected);

    STTx const assembled{ttPUBLIC_KEY_SET, [&](STObject& object) {
                             object.setAccountID(sfAccount, account);
                             object.setFieldVL(sfKeyForm, makeSlice(firstVectorKeyForm()));
                         }};
    EXPECT_EQ(assembled.publishedKeyID(), expected);

    uint160 keyID;
    ASSERT_TRUE(keyID.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD"));
    STTx const deletesKey{ttPUBLIC_KEY_SET, [&](STObject& object) {
                              object.setAccountID(sfAccount, account);
                              object.setFieldH160(sfKeyID, keyID);
                          }};
    EXPECT_EQ(deletesKey.publishedKeyID(), std::nullopt);

    STTx const payment{
        ttPAYMENT, [&](STObject& object) { object.setAccountID(sfAccount, account); }};
    EXPECT_EQ(payment.publishedKeyID(), std::nullopt);
}

TEST(UOVKeyTest, sttx_role_object_without_signing_key)
{
    auto const& publicKey = senderKeys().first;
    auto const& secretKey = senderKeys().second;

    // An AccountSet that its account signs, with a sponsor and the given
    // SponsorSignature. SponsorSignature is not a signing field.
    auto const sponsored = [&](STObject const& sponsorSignature) {
        auto fields = accountSetFields();
        fields.setAccountID(sfSponsor, calcAccountID(publicKey));
        fields.setFieldU32(sfSponsorFlags, 0);
        fields.setFieldVL(sfSigningPubKey, publicKey.slice());
        fields.setFieldObject(sfSponsorSignature, sponsorSignature);
        STTx tx{std::move(fields)};
        tx.sign(publicKey, secretKey);
        return tx;
    };

    // A SponsorSignature that holds only a signature reads as a multi-signature
    // with no signers.
    STObject onlySignature{sfSponsorSignature};
    onlySignature.setFieldVL(sfTxnSignature, Blob(135, 0));
    auto const withOnlySignature = sponsored(onlySignature);
    EXPECT_EQ(signatureCheck(withOnlySignature), "Sponsor: Empty SigningPubKey.");
    EXPECT_EQ(withOnlySignature.keyReferences().size(), 0u);
}

TEST(UOVKeyTest, key_type_from_byte)
{
    // The type byte of OV-Ip is 0x01, and no other byte names a type.
    EXPECT_EQ(uov::parameterSetFromByte(0x01), uov::ParameterSet::UovIp);
    EXPECT_EQ(uov::parameterSetFromByte(0x00), std::nullopt);
    EXPECT_EQ(uov::parameterSetFromByte(0x02), std::nullopt);
    EXPECT_EQ(uov::parameterSetFromByte(0xFF), std::nullopt);
}

TEST(UOVKeyTest, make_inline_key)
{
    // The public key of the first vector without its two prefix bytes.
    auto const& keyForm = firstVectorKeyForm();
    ASSERT_EQ(keyForm.size(), 46'593u);
    Slice const raw{keyForm.data() + 2, keyForm.size() - 2};
    ASSERT_EQ(raw.size(), 46'591u);

    auto const made = uov::makeKeyForm(uov::ParameterSet::UovIp, raw);
    EXPECT_EQ(made.size(), 46'593u);
    EXPECT_EQ(
        sha256Hex(makeSlice(made)),
        "4DCE7B4290E90E8CABC66177870BC0C509864F8476E49474EE548A57A9322234");
}

TEST(UOVKeyTest, enabled_public_key_type)
{
    auto const& rules = uovRules();
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x02)), rules), KeyType::Secp256k1);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xED)), rules), KeyType::Ed25519);

    // No UOV form is a key of an enabled type: a validator reference, an account reference
    // and a key form.
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF2)), rules), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF1)), rules), std::nullopt);
    ASSERT_EQ(firstVectorKeyForm().size(), 46'593u);
    EXPECT_EQ(publicKeyType(makeSlice(firstVectorKeyForm()), rules), std::nullopt);
}

TEST(UOVKeyTest, sttx_key_references)
{
    auto const account = calcAccountID(senderKeys().first);
    auto const idOf = [](std::string_view hex) {
        AccountID id;
        if (!id.parseHex(hex))
            Throw<std::invalid_argument>("bad hex in a key id");
        return id;
    };

    // A Payment with the given SigningPubKey.
    auto const signedBy = [&account](Slice const& signingPubKey) {
        return STTx{ttPAYMENT, [&](STObject& object) {
                        object.setAccountID(sfAccount, account);
                        object.setFieldVL(sfSigningPubKey, signingPubKey);
                    }};
    };

    // An account reference gives its key id.
    EXPECT_EQ(
        signedBy(makeSlice(unhex("F16CC356BC0F87F99450C66C29043BC4EC314B4CDD"))).keyReferences(),
        std::vector{idOf("6CC356BC0F87F99450C66C29043BC4EC314B4CDD")});

    // A secp256k1 key gives none.
    EXPECT_EQ(signedBy(senderKeys().first.slice()).keyReferences(), std::vector<AccountID>{});

    // Two Signers, one with a secp256k1 key and one with a reference: the id of the
    // reference only.
    STTx const multiSigned{
        ttPAYMENT, [&](STObject& object) {
            object.setAccountID(sfAccount, account);
            object.setFieldVL(sfSigningPubKey, Slice{});
            STArray signers{sfSigners};
            for (auto const& key :
                 {Blob(senderKeys().first.slice().begin(), senderKeys().first.slice().end()),
                  unhex("F141EF5307956C374A7F5F65ACE840BB520DB772F9")})
            {
                auto signer = STObject::makeInnerObject(sfSigner);
                signer.setAccountID(sfAccount, account);
                signer.setFieldVL(sfSigningPubKey, key);
                signer.setFieldVL(sfTxnSignature, Blob(1, 0));
                signers.pushBack(std::move(signer));
            }
            object.setFieldArray(sfSigners, signers);
        }};
    EXPECT_EQ(
        multiSigned.keyReferences(), std::vector{idOf("41EF5307956C374A7F5F65ACE840BB520DB772F9")});
}

// The bytes of a signed PublicKeySet transaction, made once and kept. The
// transaction carries all three fields of its type, which no valid
// transaction does, so that one transaction holds the code of each. The key
// form of the first vector goes between the two parts.
TEST(UOVKeyTest, key_transaction_keeps_its_bytes)
{
    std::string const hex =
        std::string{
            "120060240000000168400000000000B60B7321038AAE247B2344B1837FBED8F57389C8C11774510A"
            "3F7D784F2A09F0CB6843236C74473045022100D7490DE23214C496CA863E9CA7C7EB7B02F9B6991B"
            "B5CC8E9AEE972391BF622E02202F6B3610E25279291B174CAAA9CA1C29D0E7DF0AF57499EAA9C180"
            "52C4BD57927034F18540"} +
        strHex(firstVectorKeyForm()) +
        "7035874430105207FDD2C6E8F050AC339484193C50E386682A0B2F3A5DF588413FBA482308FF4461"
        "A1E0347B755E191805E1B05441BE437D51EEBF028C88701FCEEC36B72850157787C126171D8D2641"
        "A15A4C1B44FAC459DDD4ED8F29389BF70B8FC96CC81E6D196CF1F46129CC8973CF8A43B0424F7326"
        "DF2FECD58C53B97B03675AF949D7CBCEB1198114EBD179511B93BE472C604E10FA59AB5A03A20957"
        "05116CC356BC0F87F99450C66C29043BC4EC314B4CDD";
    auto const bytes = unhex(hex);
    SerialIter sit{makeSlice(bytes)};
    STTx const tx{sit};

    EXPECT_EQ(strHex(tx.getSerializer().slice()), hex);
    EXPECT_EQ(
        to_string(tx.getTransactionID()),
        "FDDA22A1622484E207872C639F142766B0F34B5AD756897D0C63898B102DDBCF");
    EXPECT_EQ(tx.getTxnType(), ttPUBLIC_KEY_SET);

    auto const json = tx.getJson(JsonOptions::Values::None);
    EXPECT_EQ(json["TransactionType"].asString(), "PublicKeySet");
    EXPECT_EQ(json["KeyForm"].asString(), strHex(firstVectorKeyForm()));
    EXPECT_EQ(json["KeyID"].asString(), "6CC356BC0F87F99450C66C29043BC4EC314B4CDD");
    EXPECT_EQ(json["KeySignature"].asString().size(), 2 * 135u);
}

// The bytes of a PublishedKey ledger entry, made once and kept. The 46,591
// byte key of the first vector goes between the two parts.
TEST(UOVKeyTest, key_entry_keeps_its_bytes)
{
    auto const rawKeyHex = strHex(uov::rawKey(makeSlice(firstVectorKeyForm())));
    std::string const hex =
        std::string{
            "1100922200000000250000000334000000000000000055FDDA22A1622484E207872C639F142766B0"
            "F34B5AD756897D0C63898B102DDBCF7033F1853E"} +
        rawKeyHex + "8214EBD179511B93BE472C604E10FA59AB5A03A2095700101701";
    auto const bytes = unhex(hex);
    EXPECT_EQ(
        to_string(sha512Half(makeSlice(bytes))),
        "9E03EB9F68C63C543D714F7C25385B3BEA7D3312FD49F4910B039DDC9AB5299B");

    uint256 index;
    ASSERT_TRUE(index.parseHex("658F4F081925D08D939FDED326731153F24CD97F39F69EAABB5A2C64676F403C"));
    // The index is that of the key id of the first vector, so it also pins
    // the key space of the entry.
    AccountID keyID;
    ASSERT_TRUE(keyID.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD"));
    EXPECT_EQ(keylet::publishedKey(keyID).key, index);
    SerialIter sit{makeSlice(bytes)};
    STLedgerEntry const entry{sit, index};

    Serializer serialized;
    entry.add(serialized);
    EXPECT_EQ(strHex(serialized.slice()), hex);
    EXPECT_EQ(entry.getType(), ltPUBLISHED_KEY);

    auto const json = entry.getJson(JsonOptions::Values::None);
    EXPECT_EQ(json["LedgerEntryType"].asString(), "PublishedKey");
    EXPECT_EQ(json["PublicKeyType"].asUInt(), 1u);
    EXPECT_EQ(json["PublicKeyData"].asString(), rawKeyHex);
}
