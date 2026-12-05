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
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/detail/pqov.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/json_get_or_throw.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>
#include <xrpl/protocol_autogen/transactions/PQKeySet.h>

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

// Written from pqov fac2ec1's own portable build. Each signature was made with
// the salt that ends it.
struct UOVVector
{
    std::string_view seed;
    std::string_view keyFormSha256;
    std::string_view keyID;
    std::string_view accountReference;
    std::string_view keyHash;
    std::string_view validatorReference;
    std::string_view message;
    std::string_view signature;
};

constexpr UOVVector kVectors[] = {
    {
        .seed = "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F",
        .keyFormSha256 = "4DCE7B4290E90E8CABC66177870BC0C509864F8476E49474EE548A57A9322234",
        .keyID = "6CC356BC0F87F99450C66C29043BC4EC314B4CDD",
        .accountReference = "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD",
        .keyHash = "F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7",
        .validatorReference = "F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7",
        .message = "7872706C6420756F76207465737420766563746F72206D65737361676520302E",
        .signature =
            "59499B80EE9FBB1E322E5AD748CCF39FC4EF38BE3D636579714029F6A3CB71522BB8699EADABCFC3EE9E"
            "648CDD1FD4B3ED76CDA68C2D7AFDA7A2DDFF51B62DEB549EF4AF2E4252647C15A9E2999C472098D5A5DE"
            "E2E4521368FA2136E7DCA0E9354990E608C1C5C9C0F723D48B98F840BC251F36269DC5A0A1A2A3A4A5A6"
            "A7A8A9AAABACADAEAF",
    },
    {
        .seed = "FFFEFDFCFBFAF9F8F7F6F5F4F3F2F1F0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1E0",
        .keyFormSha256 = "5217B796F1CE3BCB85E38319ABBD60A4D8814D85001217C1C94B7B3B24244C42",
        .keyID = "41EF5307956C374A7F5F65ACE840BB520DB772F9",
        .accountReference = "F141EF5307956C374A7F5F65ACE840BB520DB772F9",
        .keyHash = "6BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4",
        .validatorReference = "F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4",
        .message = "7872706C6420756F76207465737420766563746F72206D65737361676520312E",
        .signature =
            "1C4BADFD4E8B27186D8B7AD5D724AD26A8D988A9B906994AC2D7FC214558ECC377251122C0BB93DE3607"
            "4A68DC17EAFB51695E6D1071DDFE13A110869231C32D9B3F1AE9361065D3B7CE35FF6BC3B1874B6E0C86"
            "CD325C909A0068DB83E353E3F351C3B07D5EA16B91B4A2300F263667B72B1980ABE74EB0B1B2B3B4B5B6"
            "B7B8B9BABBBCBDBEBF",
    },
    {
        .seed = "5A0F3C96E1278B44D2196EA370BD08C531F49A572CE863B00D864FDA157BC922",
        .keyFormSha256 = "9121CCC8DA1F19D236DDF3257C310547A4D10D19CF93865031F826A897C0FE75",
        .keyID = "5A66A1F04CD0EAA38D098A5A5CE68AF152D2300C",
        .accountReference = "F15A66A1F04CD0EAA38D098A5A5CE68AF152D2300C",
        .keyHash = "DE1619602073A5293F67B181D06F248293A181BFF3A32C68BC8056633A728D25",
        .validatorReference = "F2DE1619602073A5293F67B181D06F248293A181BFF3A32C68BC8056633A728D25",
        .message = "7872706C6420756F76207465737420766563746F72206D65737361676520322E",
        .signature =
            "2F6CE93AFF56585D17EA78FA4898B7D0DC793396632DEF01F7286D63AE1F6D5EC7FFFF05D83803FD0732"
            "575760B0C435D521E054ECB82BE026D28CE5AED9A2B5B6853B8B70C4A11976CFAB7143F70F415E4D9FBF"
            "ABBEC497AFFFEC21CF0C4E8DCC7B5D914EA8F71B1EA0981098E35397C46FC1CFE4AC53C0C1C2C3C4C5C6"
            "C7C8C9CACBCCCDCECF",
    },
};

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
    auto keyForm = pq::publicKeyFromSeed(pq::KeyType::UovIp, makeSlice(seed));
    if (!keyForm)
        Throw<std::runtime_error>("pq::publicKeyFromSeed failed");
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

// A wallet's UOV key, from pqov fac2ec1: its 32 byte seed, its account
// reference and the address of the key id that the reference carries.
constexpr std::string_view kWalletSeed =
    "77AAED2698D56D6676323629160F4EEF21CFD9EE3D0745CC78FA291461F98278";
constexpr std::string_view kWalletReference = "F1B828679F57F8DD6C7B3AC9672C7BACF3985CD473";

// The key form of the wallet key, made once for the cases that share it.
Blob const&
walletKeyForm()
{
    static Blob const kKeyForm = keyFormFromSeed(kWalletSeed);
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

// An AccountSet whose SigningPubKey is the account reference of the second
// vector. No case that uses it reaches the verification of its signature.
STTx
referenceSigned()
{
    auto fields = accountSetFields();
    fields.setFieldVL(sfSigningPubKey, unhex(kVectors[1].accountReference));
    fields.setFieldVL(sfTxnSignature, Blob(135, 0));
    return STTx{std::move(fields)};
}

// The transaction of `fields`, multi-signed by the wallet key alone: an empty
// SigningPubKey and one Signers entry that holds the wallet's account, its
// account reference and its signature.
STTx
walletMultiSigned(STObject fields)
{
    auto const reference = unhex(kWalletReference);
    auto const account = pq::referenceAccountID(makeSlice(reference));
    fields.setFieldVL(sfSigningPubKey, Slice{});
    auto const data = buildMultiSigningData(fields, account, HashPrefix::TxMultiSign);
    auto const signature =
        pq::sign(pq::KeyType::UovIp, makeSlice(unhex(kWalletSeed)), data.slice());
    if (!signature)
        Throw<std::runtime_error>("pq::sign failed");

    auto signer = STObject::makeInnerObject(sfSigner);
    signer.setAccountID(sfAccount, account);
    signer.setFieldVL(sfSigningPubKey, reference);
    signer.setFieldVL(sfTxnSignature, *signature);
    STArray signers{sfSigners};
    signers.push_back(std::move(signer));
    fields.setFieldArray(sfSigners, signers);
    return STTx{std::move(fields)};
}

// The error checkSign() gives, or std::nullopt when every signature passes.
std::optional<std::string>
signatureError(
    STTx const& tx,
    STTx::PQKeyLookup const& lookup = {},
    STTx::PQReferencePolicy policy = STTx::PQReferencePolicy::Reject)
{
    auto const result = tx.checkSign(uovRules(), lookup, policy);
    if (result)
        return std::nullopt;
    return result.error();
}

// A lookup that fails, as a ledger that cannot be read does.
std::optional<Blob>
failingLookup(AccountID const&)
{
    Throw<std::runtime_error>("lookup failed");
}

// The SIMD pqov variant this host runs, the one pq::implementationName()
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

struct UOVVectorTest : ::testing::TestWithParam<UOVVector>
{
};

}  // namespace

TEST(UOVForms, thirty_three_bytes_by_first_byte)
{
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x02))), KeyType::Secp256k1);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x03))), KeyType::Secp256k1);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xED))), KeyType::Ed25519);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF2))), KeyType::UOV);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF0))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF1))), std::nullopt);
}

TEST(UOVForms, account_reference_is_21_bytes_with_f1)
{
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF1))), KeyType::UOV);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF0))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF2))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(20, 0xF1))), std::nullopt);
    EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(22, 0xF1))), std::nullopt);
}

TEST(UOVForms, node_id_of_a_validator_reference)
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

TEST(UOVForms, validator_master_key)
{
    auto const isMasterKey = [](Blob const& key, EnabledAlgorithms const& enabled) {
        return keyAlgorithmFor(makeSlice(key), KeyRole::ValidatorMaster, enabled) != nullptr;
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

TEST(UOVForms, public_key_type_takes_the_rules)
{
    // Rules keeps a reference to its presets, so they outlive it.
    std::unordered_set<uint256, beast::Uhash<>> const none;
    std::unordered_set<uint256, beast::Uhash<>> const uov{featureQuantumUOV};
    Rules const off{none};
    Rules const on{uov};

    auto const secp = derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    auto const ed = derivePublicKey(KeyType::Ed25519, randomSecretKey());

    // A classical key has its type under any rules. Neither uov reference is
    // an account key under any rules.
    for (auto const* rules : {&off, &on})
    {
        EXPECT_EQ(publicKeyType(secp.slice(), *rules), KeyType::Secp256k1);
        EXPECT_EQ(publicKeyType(ed.slice(), *rules), KeyType::Ed25519);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0xF2)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(21, 0xF1)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(makeSlice(bytesStartingWith(33, 0x05)), *rules), std::nullopt);
        EXPECT_EQ(publicKeyType(Slice{}, *rules), std::nullopt);
    }
}

TEST(UOVForms, signing_key_account_id)
{
    // Rules keeps a reference to its presets, so they outlive it.
    std::unordered_set<uint256, beast::Uhash<>> const none;
    std::unordered_set<uint256, beast::Uhash<>> const uov{featureQuantumUOV};
    Rules const off{none};
    Rules const on{uov};

    auto const secp = derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    auto const ed = derivePublicKey(KeyType::Ed25519, randomSecretKey());
    Blob accountReference(pq::kReferenceBytes, 0x11);
    accountReference[0] = pq::kReferencePrefix;
    Blob validatorReference(pq::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = pq::kValidatorReferencePrefix;
    Blob const garbage(33, 0x05);

    for (auto const* rules : {&off, &on})
    {
        EXPECT_EQ(pq::signingKeyAccountID(secp.slice(), *rules), calcAccountID(secp));
        EXPECT_EQ(pq::signingKeyAccountID(ed.slice(), *rules), calcAccountID(ed));
        EXPECT_FALSE(pq::signingKeyAccountID(makeSlice(validatorReference), *rules));
        EXPECT_FALSE(pq::signingKeyAccountID(makeSlice(garbage), *rules));
        EXPECT_FALSE(pq::signingKeyAccountID(Slice{}, *rules));
    }
    EXPECT_FALSE(pq::signingKeyAccountID(makeSlice(accountReference), off));
    EXPECT_EQ(
        pq::signingKeyAccountID(makeSlice(accountReference), on),
        pq::referenceAccountID(makeSlice(accountReference)));
}

TEST(UOVForms, base58_public_key_is_never_a_uov_form)
{
    // A reference has no Base58 form: parseBase58 refuses both forms in both token types.
    Blob validatorReference(pq::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = pq::kValidatorReferencePrefix;
    Blob accountReference(pq::kReferenceBytes, 0x11);
    accountReference[0] = pq::kReferencePrefix;
    for (auto const type : {TokenType::NodePublic, TokenType::AccountPublic})
    {
        for (auto const& reference : {validatorReference, accountReference})
        {
            auto const text = encodeBase58Token(type, reference.data(), reference.size());
            EXPECT_FALSE(parseBase58<PublicKey>(type, text).has_value());
        }
    }
}

TEST(UOVForms, json_public_key_is_never_a_uov_form)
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

    Blob validatorReference(pq::kValidatorReferenceBytes, 0x22);
    validatorReference[0] = pq::kValidatorReferencePrefix;
    Blob accountReference(pq::kReferenceBytes, 0x11);
    accountReference[0] = pq::kReferencePrefix;
    for (auto const& reference : {validatorReference, accountReference})
        EXPECT_THROW(parse(strHex(reference)), json::JsonTypeMismatchError);
}

TEST(UOVForms, node_public_text_of_a_validator_reference)
{
    PublicKey const reference{makeSlice(unhex(kVectors[0].validatorReference))};
    auto const text = toNodePublicText(reference);
    EXPECT_EQ(text, kVectors[0].validatorReference);
    EXPECT_EQ(parseNodePublicText(text), reference);

    // The Base58 form of a reference, and an account reference, are not node keys.
    EXPECT_EQ(parseNodePublicText(toBase58(TokenType::NodePublic, reference)), std::nullopt);
    EXPECT_EQ(parseNodePublicText(std::string(kVectors[0].accountReference)), std::nullopt);

    // A secp256k1 key keeps its Base58 form, and its hex is not its text.
    auto const secp = derivePublicKey(
        KeyType::Secp256k1, generateSecretKey(KeyType::Secp256k1, generateSeed("uov")));
    EXPECT_EQ(parseNodePublicText(toNodePublicText(secp)), secp);
    EXPECT_EQ(parseNodePublicText(strHex(secp)), std::nullopt);
}

TEST(UOVForms, key_form_is_not_a_public_key)
{
    auto keyForm = bytesStartingWith(46593, 0xF0);
    keyForm[1] = 0x01;
    EXPECT_EQ(pq::inlineKeyType(makeSlice(keyForm)), pq::KeyType::UovIp);
    EXPECT_EQ(publicKeyType(makeSlice(keyForm)), std::nullopt);

    keyForm[1] = 0x02;
    EXPECT_EQ(pq::inlineKeyType(makeSlice(keyForm)), std::nullopt);

    keyForm[0] = 0xF1;
    keyForm[1] = 0x01;
    EXPECT_EQ(pq::inlineKeyType(makeSlice(keyForm)), std::nullopt);

    auto shortForm = bytesStartingWith(46592, 0xF0);
    shortForm[1] = 0x01;
    EXPECT_EQ(pq::inlineKeyType(makeSlice(shortForm)), std::nullopt);
}

TEST_P(UOVVectorTest, key_form_digest_and_ids)
{
    auto const& v = GetParam();
    auto const keyForm = keyFormFromSeed(v.seed);

    ASSERT_EQ(keyForm.size(), 46593u);
    EXPECT_EQ(keyForm[0], 0xF0);
    EXPECT_EQ(keyForm[1], 0x01);
    EXPECT_EQ(sha256Hex(makeSlice(keyForm)), v.keyFormSha256);
    EXPECT_EQ(strHex(pq::calcAccountID(makeSlice(keyForm))), v.keyID);
    EXPECT_EQ(to_string(pq::calcKeyHash(makeSlice(keyForm))), v.keyHash);

    auto const accountReference = pq::makeReference(pq::calcAccountID(makeSlice(keyForm)));
    EXPECT_EQ(strHex(accountReference), v.accountReference);
    EXPECT_EQ(strHex(pq::makeValidatorReference(makeSlice(keyForm))), v.validatorReference);

    PublicKey const reference{makeSlice(accountReference)};
    EXPECT_EQ(publicKeyType(reference), KeyType::UOV);
    EXPECT_EQ(strHex(calcAccountID(reference)), v.keyID);
}

TEST_P(UOVVectorTest, pqov_signature_verifies)
{
    auto const& v = GetParam();
    auto const keyForm = keyFormFromSeed(v.seed);

    EXPECT_TRUE(
        pq::verify(makeSlice(keyForm), makeSlice(unhex(v.message)), makeSlice(unhex(v.signature))));
}

TEST_P(UOVVectorTest, tampered_signature_refused)
{
    auto const& v = GetParam();
    auto const keyForm = keyFormFromSeed(v.seed);
    auto signature = unhex(v.signature);
    signature[7] ^= 0x01;

    EXPECT_FALSE(pq::verify(makeSlice(keyForm), makeSlice(unhex(v.message)), makeSlice(signature)));
}

INSTANTIATE_TEST_SUITE_P(UOV, UOVVectorTest, ::testing::ValuesIn(kVectors));

TEST(UOVSign, signature_from_seed_verifies)
{
    auto const seed = unhex(kVectors[0].seed);
    auto const message = unhex(kVectors[0].message);
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));

    ASSERT_TRUE(signature.has_value());
    EXPECT_EQ(signature->size(), 135u);
    EXPECT_TRUE(
        pq::verify(
            makeSlice(keyFormFromSeed(kVectors[0].seed)),
            makeSlice(message),
            makeSlice(*signature)));
}

TEST(UOVSign, reference_verifies_no_signature)
{
    auto const keyForm = makeSlice(firstVectorKeyForm());
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);
    ASSERT_TRUE(pq::verify(keyForm, makeSlice(message), makeSlice(signature)));

    // The signature of the key form is not one that either reference of the
    // key verifies: verify() and verifyDigest() have no uov operation.
    PublicKey const validatorReference{makeSlice(unhex(kVectors[0].validatorReference))};
    PublicKey const accountReference{makeSlice(unhex(kVectors[0].accountReference))};
    EXPECT_FALSE(verify(validatorReference, makeSlice(message), makeSlice(signature)));
    EXPECT_FALSE(verify(accountReference, makeSlice(message), makeSlice(signature)));

    auto const digest = sha512Half(makeSlice(message));
    EXPECT_FALSE(verifyDigest(validatorReference, digest, makeSlice(signature)));
    EXPECT_FALSE(verifyDigest(accountReference, digest, makeSlice(signature)));

    // Ed25519 has no digest operation.
    auto const ed = generateKeyPair(KeyType::Ed25519, generateSeed("masterpassphrase"));
    auto const edSignature = sign(ed.first, ed.second, makeSlice(message));
    EXPECT_TRUE(verify(ed.first, makeSlice(message), edSignature));
    EXPECT_FALSE(verifyDigest(ed.first, digest, edSignature));
}

TEST(UOVSign, account_reference_signs_with_the_seed)
{
    auto const seed = unhex(kVectors[0].seed);
    auto const message = unhex(kVectors[0].message);
    PublicKey const accountReference{makeSlice(unhex(kVectors[0].accountReference))};
    SecretKey const secretKey{makeSlice(seed)};

    auto const signature = sign(accountReference, secretKey, makeSlice(message));
    EXPECT_EQ(signature.size(), 135u);
    EXPECT_TRUE(pq::verify(makeSlice(firstVectorKeyForm()), makeSlice(message), signature));
}

TEST(UOVSignDeathTest, derive_public_key_has_no_uov_operation)
{
    SecretKey const secretKey{makeSlice(unhex(kVectors[0].seed))};
    EXPECT_DEATH((void)derivePublicKey(KeyType::UOV, secretKey), "derivePublicKey: bad key type");
}

TEST(UOVSign, signature_of_another_key_refused)
{
    EXPECT_FALSE(
        pq::verify(
            makeSlice(keyFormFromSeed(kVectors[1].seed)),
            makeSlice(unhex(kVectors[0].message)),
            makeSlice(unhex(kVectors[0].signature))));
}

TEST(UOVRetain, retained_key_outlives_the_cache)
{
    auto const keyForm = keyFormFromSeed(kVectors[2].seed);
    auto const retained = pq::retainExpandedKey(makeSlice(keyForm));
    ASSERT_NE(retained, nullptr);
    EXPECT_EQ(retained->size(), 321300u);

    // Fill the account key cache (64 keys) and one key more, each from a
    // ledger entry and with a signature that verifies.
    std::optional<Blob> first;
    for (std::uint8_t i = 0; i < 65; ++i)
    {
        Blob const seed(32, i);
        auto const other = pq::publicKeyFromSeed(pq::KeyType::UovIp, makeSlice(seed));
        ASSERT_TRUE(other.has_value());
        auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(seed));
        ASSERT_TRUE(signature.has_value());
        EXPECT_TRUE(pq::verifyLedgerKey(makeSlice(*other), makeSlice(seed), makeSlice(*signature)));
        if (!first)
            first = other;
    }

    // The account key cache is bounded: its oldest key is gone.
    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(*first)));

    // The held expansion is still the one given out.
    EXPECT_EQ(pq::retainExpandedKey(makeSlice(keyForm)).get(), retained.get());
}

TEST(UOVCache, refused_signature_caches_no_key)
{
    Blob const seed(32, 0xA1);
    auto const keyForm = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};

    EXPECT_FALSE(pq::verify(makeSlice(keyForm), makeSlice(message), makeSlice(Blob(135, 0))));
    EXPECT_FALSE(
        pq::verifyLedgerKey(makeSlice(keyForm), makeSlice(message), makeSlice(Blob(135, 0))));
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(keyForm)));
}

TEST(UOVCache, key_of_no_ledger_entry_is_not_cached)
{
    Blob const seed(32, 0xA2);
    auto const keyForm = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_TRUE(pq::verify(makeSlice(keyForm), makeSlice(message), makeSlice(*signature)));
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(keyForm)));
}

TEST(UOVCache, ledger_key_is_cached_once_it_verifies)
{
    Blob const seed(32, 0xA3);
    auto const keyForm = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    EXPECT_TRUE(pq::verifyLedgerKey(makeSlice(keyForm), makeSlice(message), makeSlice(*signature)));
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(keyForm)));
}

TEST(UOVCache, other_keys_do_not_push_out_a_ledger_key)
{
    Blob const seed(32, 0xA4);
    auto const keyForm = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    ASSERT_TRUE(pq::verifyLedgerKey(makeSlice(keyForm), makeSlice(message), makeSlice(*signature)));

    // More keys than the account key cache holds, as junk PQKeySignatures and
    // untrusted manifests bring them: keys of no ledger entry, signatures that
    // do not verify.
    for (std::uint8_t i = 0; i < 65; ++i)
    {
        Blob const junkSeed(32, static_cast<std::uint8_t>(0x50 + i));
        auto const junk = pq::publicKeyFromSeed(pq::KeyType::UovIp, makeSlice(junkSeed));
        ASSERT_TRUE(junk.has_value());
        EXPECT_FALSE(pq::verify(makeSlice(*junk), makeSlice(message), makeSlice(Blob(135, 0))));
    }

    EXPECT_TRUE(pq::isExpansionCached(makeSlice(keyForm)));
}

TEST(UOVCache, manifest_key_is_expanded_once)
{
    Blob const seed(32, 0xA5);
    auto const keyForm = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());

    auto const expanded = pq::cacheManifestKey(makeSlice(keyForm));
    ASSERT_NE(expanded, nullptr);
    EXPECT_EQ(expanded->size(), 321300u);
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(keyForm)));

    // Each verify uses the cached expansion: the cache gives out the same one
    // after them and expands nothing again.
    for (int i = 0; i < 3; ++i)
        EXPECT_TRUE(pq::verify(makeSlice(keyForm), makeSlice(message), makeSlice(*signature)));
    EXPECT_EQ(pq::cacheManifestKey(makeSlice(keyForm)).get(), expanded.get());
}

TEST(UOVCache, manifest_key_cache_is_bounded)
{
    Blob const seed(32, 0xA6);
    auto const ledgerKey = keyFormFromSeed(strHex(seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    ASSERT_TRUE(
        pq::verifyLedgerKey(makeSlice(ledgerKey), makeSlice(message), makeSlice(*signature)));

    // Cache the keys of more unlisted validators than the cache holds (64).
    std::vector<Blob> keys;
    for (std::uint8_t i = 0; i < 65; ++i)
    {
        Blob const manifestSeed(32, static_cast<std::uint8_t>(0xB0 + i));
        auto key = pq::publicKeyFromSeed(pq::KeyType::UovIp, makeSlice(manifestSeed));
        ASSERT_TRUE(key.has_value());
        EXPECT_NE(pq::cacheManifestKey(makeSlice(*key)), nullptr);
        keys.push_back(std::move(*key));
    }

    // The oldest key is gone, the newest is kept, and the account key cache
    // keeps its key.
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(keys.front())));
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(keys.back())));
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(ledgerKey)));
}

TEST(UOVCache, manifest_key_not_a_key_form)
{
    EXPECT_EQ(pq::cacheManifestKey(makeSlice(bytesStartingWith(46593, 0xF1))), nullptr);
}

TEST(UOVRetain, not_a_key_form)
{
    EXPECT_EQ(pq::retainExpandedKey(makeSlice(bytesStartingWith(46593, 0xF1))), nullptr);
}

TEST(UOVSeed, family_seed_gives_its_sha512_half)
{
    // The family seed of "masterpassphrase"; the expected value is the first
    // 32 bytes of SHA-512 of its 16 bytes, from Python's hashlib.
    Seed const seed{makeSlice(unhex("DEDCE9CE67B451D852FD4E846FCDE31C"))};

    EXPECT_EQ(
        to_string(pq::seedFromFamilySeed(seed)),
        "93D09224D09221B8845E7A9772E0D6259CD01029C557CD95978CC674E0192B25");
}

TEST(UOVImplementations, portable_matches_simd)
{
    auto const simd = simdPqov();
    if (!simd)
        GTEST_SKIP() << "no SIMD pqov variant on this host";
    EXPECT_EQ(std::string(pq::implementationName()), simd->name);

    auto const seed = unhex(kVectors[2].seed);
    auto const message = unhex(kVectors[2].message);
    std::vector<std::uint8_t> portableCpk(46591);
    std::vector<std::uint8_t> simdCpk(46591);
    std::vector<std::uint8_t> sk(278087);
    ASSERT_EQ(
        pqov_uov_Ip_pkc_ref_generate_keypair_pkc(portableCpk.data(), sk.data(), seed.data()), 0);
    ASSERT_EQ(simd->keypair(simdCpk.data(), sk.data(), seed.data()), 0);
    EXPECT_EQ(portableCpk, simdCpk);

    std::vector<std::uint8_t> portablePk(321300);
    std::vector<std::uint8_t> simdPk(321300);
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

TEST(UOVImplementations, portable_and_simd_refuse_a_changed_signature)
{
    auto const simd = simdPqov();
    if (!simd)
        GTEST_SKIP() << "no SIMD pqov variant on this host";

    auto const keyForm = keyFormFromSeed(kVectors[2].seed);
    auto const message = unhex(kVectors[2].message);
    auto const signature = unhex(kVectors[2].signature);
    std::vector<std::uint8_t> portablePk(321300);
    std::vector<std::uint8_t> simdPk(321300);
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

TEST(UOVForms, form_predicates)
{
    auto keyForm = bytesStartingWith(46'593, 0xF0);
    keyForm[1] = 0x01;
    EXPECT_TRUE(pq::isInlineKey(makeSlice(keyForm)));
    keyForm[1] = 0x02;
    EXPECT_FALSE(pq::isInlineKey(makeSlice(keyForm)));
    keyForm[0] = 0xF1;
    keyForm[1] = 0x01;
    EXPECT_FALSE(pq::isInlineKey(makeSlice(keyForm)));
    auto shortForm = bytesStartingWith(46'592, 0xF0);
    shortForm[1] = 0x01;
    EXPECT_FALSE(pq::isInlineKey(makeSlice(shortForm)));

    // Fewer bytes than the prefix and the type byte.
    Blob const prefixOnly{0xF0};
    EXPECT_EQ(pq::inlineKeyType(Slice{}), std::nullopt);
    EXPECT_EQ(pq::inlineKeyType(makeSlice(prefixOnly)), std::nullopt);
    EXPECT_FALSE(pq::isInlineKey(Slice{}));
    EXPECT_FALSE(pq::isInlineKey(makeSlice(prefixOnly)));

    EXPECT_TRUE(pq::isKeyReference(makeSlice(bytesStartingWith(21, 0xF1))));
    EXPECT_FALSE(pq::isKeyReference(makeSlice(bytesStartingWith(21, 0xF0))));
    EXPECT_FALSE(pq::isKeyReference(makeSlice(bytesStartingWith(20, 0xF1))));
    EXPECT_FALSE(pq::isKeyReference(makeSlice(bytesStartingWith(22, 0xF1))));
    EXPECT_FALSE(pq::isKeyReference(makeSlice(bytesStartingWith(33, 0xF2))));

    EXPECT_TRUE(pq::isValidatorReference(makeSlice(bytesStartingWith(33, 0xF2))));
    EXPECT_FALSE(pq::isValidatorReference(makeSlice(bytesStartingWith(33, 0xF1))));
    EXPECT_FALSE(pq::isValidatorReference(makeSlice(bytesStartingWith(32, 0xF2))));
    EXPECT_FALSE(pq::isValidatorReference(makeSlice(bytesStartingWith(34, 0xF2))));
    EXPECT_FALSE(pq::isValidatorReference(makeSlice(bytesStartingWith(21, 0xF1))));
}

TEST(UOVForms, sizes_of_ov_ip)
{
    EXPECT_EQ(pq::publicKeyBytes(pq::KeyType::UovIp), 46'591u);
    EXPECT_EQ(pq::signatureBytes(pq::KeyType::UovIp), 135u);
    EXPECT_EQ(pq::expandedPublicKeyBytes(pq::KeyType::UovIp), 321'300u);
}

TEST(UOVForms, sizes_of_an_unknown_type)
{
    // No key type has the byte 0x02. The size functions give 0 for it.
    auto const unknown = static_cast<pq::KeyType>(0x02);
    EXPECT_EQ(pq::publicKeyBytes(unknown), 0u);
    EXPECT_EQ(pq::signatureBytes(unknown), 0u);
    EXPECT_EQ(pq::expandedPublicKeyBytes(unknown), 0u);
}

TEST(UOVForms, key_type_text)
{
    EXPECT_STREQ(to_string(KeyType::UOV), "uov");
    // A value that names no key type.
    EXPECT_STREQ(to_string(static_cast<KeyType>(99)), "INVALID");
}

TEST(UOVSign, seed_of_another_size_or_type)
{
    auto const message = unhex(kVectors[0].message);

    // A seed has 32 bytes: one byte fewer and one byte more make no key.
    Blob const shortSeed(31, 0);
    Blob const longSeed(33, 0);
    EXPECT_FALSE(pq::publicKeyFromSeed(pq::KeyType::UovIp, makeSlice(shortSeed)).has_value());
    EXPECT_FALSE(
        pq::sign(pq::KeyType::UovIp, makeSlice(shortSeed), makeSlice(message)).has_value());
    EXPECT_EQ(pq::expandSecretKey(pq::KeyType::UovIp, makeSlice(longSeed)).get(), nullptr);

    // A seed of the right size makes no key of a type that does not exist.
    auto const unknown = static_cast<pq::KeyType>(0x02);
    auto const seed = unhex(kVectors[0].seed);
    EXPECT_FALSE(pq::publicKeyFromSeed(unknown, makeSlice(seed)).has_value());
    EXPECT_FALSE(pq::sign(unknown, makeSlice(seed), makeSlice(message)).has_value());
    EXPECT_EQ(pq::expandSecretKey(unknown, makeSlice(seed)).get(), nullptr);
}

TEST(UOVSign, verify_expanded)
{
    auto const& keyForm = firstVectorKeyForm();
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);

    auto const expanded =
        pq::verifyExpanded(makeSlice(keyForm), makeSlice(message), makeSlice(signature));
    ASSERT_NE(expanded, nullptr);
    EXPECT_EQ(expanded->size(), 321'300u);

    // A signature that is one byte short, and one with a changed byte.
    Blob const shortSignature(signature.begin(), signature.end() - 1);
    EXPECT_EQ(
        pq::verifyExpanded(makeSlice(keyForm), makeSlice(message), makeSlice(shortSignature)),
        nullptr);
    auto changed = signature;
    changed[7] ^= 0x01;
    EXPECT_EQ(
        pq::verifyExpanded(makeSlice(keyForm), makeSlice(message), makeSlice(changed)), nullptr);

    // Bytes that are not a key form verify nothing.
    auto const notAKeyForm = bytesStartingWith(46'593, 0xF1);
    EXPECT_EQ(
        pq::verifyExpanded(makeSlice(notAKeyForm), makeSlice(message), makeSlice(signature)),
        nullptr);
    EXPECT_FALSE(pq::verify(makeSlice(notAKeyForm), makeSlice(message), makeSlice(signature)));
}

TEST(UOVCache, ledger_key_refuses_a_bad_form_or_size)
{
    auto const message = unhex(kVectors[0].message);
    auto const signature = unhex(kVectors[0].signature);

    auto const notAKeyForm = bytesStartingWith(46'593, 0xF1);
    EXPECT_FALSE(
        pq::verifyLedgerKey(makeSlice(notAKeyForm), makeSlice(message), makeSlice(signature)));

    Blob const shortSignature(signature.begin(), signature.end() - 1);
    EXPECT_FALSE(
        pq::verifyLedgerKey(
            makeSlice(firstVectorKeyForm()), makeSlice(message), makeSlice(shortSignature)));
}

TEST(UOVCache, cached_ledger_key_refuses_a_changed_signature)
{
    auto const key = newKey();
    SCOPED_TRACE(strHex(key.seed));
    Blob const message{1, 2, 3};
    auto const signature = pq::sign(pq::KeyType::UovIp, makeSlice(key.seed), makeSlice(message));
    ASSERT_TRUE(signature.has_value());
    EXPECT_TRUE(
        pq::verifyLedgerKey(makeSlice(key.keyForm), makeSlice(message), makeSlice(*signature)));

    // The key is cached now. A changed signature still fails, and the key stays cached.
    auto changed = *signature;
    changed[7] ^= 0x01;
    EXPECT_FALSE(
        pq::verifyLedgerKey(makeSlice(key.keyForm), makeSlice(message), makeSlice(changed)));
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(key.keyForm)));
}

TEST(UOVCache, not_a_key_form_is_never_cached)
{
    EXPECT_FALSE(pq::isExpansionCached(Slice{}));
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(bytesStartingWith(46'593, 0xF1))));
}

TEST(UOVRetain, retained_entry_ends_with_its_holder)
{
    auto const first = newKey();
    auto const second = newKey();
    SCOPED_TRACE(strHex(first.seed));
    SCOPED_TRACE(strHex(second.seed));

    // The first holder lets go, then a second key is retained.
    auto firstHeld = pq::retainExpandedKey(makeSlice(first.keyForm));
    ASSERT_NE(firstHeld, nullptr);
    firstHeld.reset();
    auto secondHeld = pq::retainExpandedKey(makeSlice(second.keyForm));
    ASSERT_NE(secondHeld, nullptr);
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(first.keyForm)));
    EXPECT_TRUE(pq::isExpansionCached(makeSlice(second.keyForm)));

    // The second holder lets go, and no other key is retained after it.
    secondHeld.reset();
    EXPECT_FALSE(pq::isExpansionCached(makeSlice(second.keyForm)));

    // A key whose entry ended is expanded again.
    auto const again = pq::retainExpandedKey(makeSlice(second.keyForm));
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(again->size(), 321'300u);
}

TEST(UOVRetain, retained_and_manifest_caches_share_one_expansion)
{
    auto const first = newKey();
    auto const second = newKey();
    SCOPED_TRACE(strHex(first.seed));
    SCOPED_TRACE(strHex(second.seed));

    // Retaining a key that the manifest cache holds gives the cached expansion.
    auto const cached = pq::cacheManifestKey(makeSlice(first.keyForm));
    ASSERT_NE(cached, nullptr);
    EXPECT_EQ(pq::retainExpandedKey(makeSlice(first.keyForm)).get(), cached.get());

    // Caching a key that a caller retains gives the retained expansion.
    auto const retained = pq::retainExpandedKey(makeSlice(second.keyForm));
    ASSERT_NE(retained, nullptr);
    EXPECT_EQ(pq::cacheManifestKey(makeSlice(second.keyForm)).get(), retained.get());
}

TEST(UOVSign, sttx_unresolved_reference)
{
    auto const tx = referenceSigned();
    STTx::PQKeyLookup const noKey = [](AccountID const&) -> std::optional<Blob> {
        return std::nullopt;
    };

    // With no lookup the reference fails, or is left for a later check.
    EXPECT_EQ(signatureError(tx), "Unknown PQ key reference.");
    EXPECT_EQ(signatureError(tx, {}, STTx::PQReferencePolicy::Defer), std::nullopt);
    // A lookup that holds no key for the reference.
    EXPECT_EQ(signatureError(tx, noKey), "Unknown PQ key reference.");
}

TEST(UOVSign, sttx_reference_to_another_key)
{
    auto const tx = referenceSigned();

    // The lookup answers with the key of another key id.
    STTx::PQKeyLookup const otherKey = [](AccountID const&) -> std::optional<Blob> {
        return firstVectorKeyForm();
    };
    EXPECT_EQ(signatureError(tx, otherKey), "PQ key reference does not match key.");

    // The lookup answers with bytes that are not a key form.
    STTx::PQKeyLookup const notAKeyForm = [](AccountID const&) -> std::optional<Blob> {
        return bytesStartingWith(21, 0xF1);
    };
    EXPECT_EQ(signatureError(tx, notAKeyForm), "PQ key reference does not match key.");
}

TEST(UOVSign, sttx_lookup_failure_is_a_bad_signature)
{
    EXPECT_EQ(signatureError(referenceSigned(), failingLookup), "Invalid signature.");
}

TEST(UOVSign, sttx_multi_signer_reference_errors)
{
    auto const tx = walletMultiSigned(accountSetFields());

    EXPECT_EQ(
        signatureError(tx),
        "Unknown PQ key reference. Account rH8jjCiBBEQ3ud1ZM1gQRHgscKZWqKWmi7.");
    EXPECT_EQ(
        signatureError(tx, failingLookup),
        "Invalid signature on account rH8jjCiBBEQ3ud1ZM1gQRHgscKZWqKWmi7: lookup failed.");

    STTx::PQKeyLookup const walletKey = [](AccountID const&) -> std::optional<Blob> {
        return walletKeyForm();
    };
    EXPECT_EQ(signatureError(tx, walletKey), std::nullopt);
}

TEST(UOVSign, sttx_published_key_resolves_only_its_own_id)
{
    // A PQKeySet that publishes the key of the first vector, and that the
    // wallet key signs. The published key is not the signer's key.
    auto const tx = walletMultiSigned(
        transactions::PQKeySetBuilder{
            calcAccountID(senderKeys().first), 1u, STAmount{XRPAmount{10}}}
            .setPQPublicKey(makeSlice(firstVectorKeyForm()))
            .getSTObject());

    // The signer's reference goes to the caller's lookup.
    STTx::PQKeyLookup const walletKey = [](AccountID const&) -> std::optional<Blob> {
        return walletKeyForm();
    };
    EXPECT_EQ(signatureError(tx, walletKey), std::nullopt);

    // With no lookup the signer's reference does not resolve.
    EXPECT_EQ(signatureError(tx, {}, STTx::PQReferencePolicy::Defer), std::nullopt);
    EXPECT_EQ(
        signatureError(tx),
        "Unknown PQ key reference. Account rH8jjCiBBEQ3ud1ZM1gQRHgscKZWqKWmi7.");
}

TEST(UOVSign, sttx_role_object_without_signing_key)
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
    EXPECT_EQ(signatureError(withOnlySignature), "Sponsor: Empty SigningPubKey.");
    EXPECT_EQ(withOnlySignature.pqKeyReferences().size(), 0u);
}
