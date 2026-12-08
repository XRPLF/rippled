#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>

// The PQClean header declares C functions without extern "C".
extern "C" {
#include <pqclean_falcon-padded-512_clean/api.h>
}

namespace xrpl {

namespace {

// The first entry of the NIST known-answer file that liboqs 0.16.0's kat_sig prints for
// Falcon-padded-512; the SHA-256 of that whole file is the value liboqs pins in
// tests/KATs/sig/kats.json, 91842d41138e7cfaf6e2e8f12a03c3b3411302255121e4d07d02f91a003c0395.
// The signature is the first 666 bytes of the entry's sm.
constexpr char const* kKatPublicKey =
    "096BA86CB658A8F445C9A5E4C28374BEC879C8655F68526923240918074D0147C03162E4A49200648C652803C6FD75"
    "09"
    "AE9AA799D6310D0BD42724E0635920186207000767CA5A8546B1755308C304B84FC93B069E265985B398D6B8346982"
    "87"
    "FF829AA820F17A7F4226AB21F601EBD7175226BAB256D8888F009032566D6383D68457EA155A94301870D589C678ED"
    "30"
    "4259E9D37B193BC2A7CCBCBEC51D69158C44073AEC9792630253318BC954DBF50D15028290DC2D309C7B7B02A68237"
    "44"
    "D463DA17749595CB77E6D16D20D1B4C3AAD89D320EBE5A672BB96D6CD5C1EFEC8B811200CBB062E473352540EDDEF8"
    "AF"
    "9499F8CDD1DC7C6873F0C7A6BCB7097560271F946849B7F373640BB69CA9B518AA380A6EB0A7275EE84E9C221AED88"
    "F5"
    "BFBAF43A3EDE8E6AA42558104FAF800E018441930376C6F6E751569971F47ADBCA5CA00C801988F317A18722A29298"
    "92"
    "5EA154DBC9024E120524A2D41DC0F18FD8D909F6C50977404E201767078BA9A1F9E40A8B2BA9C01B7DA3A0B73A4C2A"
    "6B"
    "4F518BBEE3455D0AF2204DDC031C805C72CCB647940B1E6794D859AAEBCEA0DEB581D61B9248BD9697B5CB974A8176"
    "E8"
    "F910469CAE0AB4ED92D2AEE9F7EB50296DAF8057476305C1189D1D9840A0944F0447FB81E511420E67891B98FA6C25"
    "70"
    "34D5A063437D379177CE8D3FA6EAF12E2DBB7EB8E498481612B1929617DA5FB45E4CDF893927D8BA842AA861D9C504"
    "71"
    "C6D0C6DF7E2BB26465A0EB6A3A709DE792AAFAAF922AA95DD5920B72B4B8856C6E632860B10F5CC08450003671AF38"
    "89"
    "61872B466400ADB815BA81EA794945D19A100622A6CA0D41C4EA620C21DC125119E372418F04402D9FA7180F7BC89A"
    "FA"
    "54F8082244A42F46E5B5ABCE87B50A7D6FEBE8D7BBBAC92657CBDA1DB7C25572A4C1D0BAEA30447A865A2B1036B880"
    "03"
    "7E2F4D26D453E9E913259779E9169B28A62EB809A5C744E04E260E1F2BBDA874F1AC674839DDB47B3148C5946DE018"
    "01"
    "48B7973D63C58193B17CD05D16E80CD7928C2A338363A23A81C0608C87505589B9DA1C617E7B70786B6754FBB30A58"
    "16"
    "810B9E126CFCC5AA49326E9D842973874B6359B5DB75610BA68A98C7B5E83F125A82522E13B83FB8F864E2A97B73B5"
    "D5"
    "44A7415B6504A13939EAB1595D64FAF41FAB25A864A574DE524405E878339877886D2FC07FA0311508252413EDFA11"
    "58"
    "466667AFF78386DAF7CB4C9B850992F96E20525330599AB601D454688E294C8C3E";

constexpr char const* kKatSecretKey =
    "59044102F3CFBE1BE03C144102F7EF75FBEF83043F7CFC20C20BEEC007DE3F041FBF0BFF401041030C40040FAE7E10"
    "3F"
    "7E100085FC013D1410C80C2F000810461C2F480BEE8017D17F07F1411BA24013C1BDF83DC407D17E07C13917F0F904"
    "40"
    "45FC40BD0FF07D07EF0003DFC1F3CFFD1FC03FEFC0B8FC6E7B0BBDBD0FE0BE17D14307EFFE0FBFC6F81FBFF43EC1F8"
    "70"
    "41D42083EC3DC2F4407BF84EC4140FC403F037F3FEC013E0FEE02180082F83FBE07BFFE043F40EC6FFB1BF200007FF"
    "BF"
    "FA0FFF6FFBCE83EBFEBEFC0FFDF3F103FC6F3FF0500A18718308007D03F200E4213BF04FFD17D000F0017A17F180E0"
    "4F"
    "FF07DEC2244048148E8704503EE06F86080243F81FFF03BF4003F07EF3DE02FBFFC00420C1F40FBDF0707E043FF5FF"
    "D0"
    "000430400C4F49F4207C142F80EC3E010BFF7C13F07FF85F7F17E07C17FF33FC4EC303FFBCFFEEC41830FF0831BDF4"
    "5F"
    "05F06FC503B0C0F84E4013E100E7E1441450C2FBEEBC0C0FBEFC60BCFFEF3CFBDF4303EF800BF2BE0BF001F01F43F4"
    "1F"
    "FE08517B001141E00144F7EF8007CEBDFFFF4213A0B9F8A0FE04103C17E0820BB1C30C30C00FFFFC00007D18017CFF"
    "90"
    "C3101E7E103040FC4FBE04213E07AF80FFEFC80FBFBD0810BCFB8FBC087FB8FFF1010C2E81002F3EF3BF01F07E41FB"
    "C0"
    "7F2C0FB8F43F401C5D81FFCEBE07C07E0BF17EEBEE830C514003FF7EF3E08403D1FFFFE105F840C20BDF0607FFFEF4"
    "6E"
    "7EFFF08000400DE830000F3F82EF9D82E84EFFF3CEC4E81E01002103102EFC080F3B0801041BAE42F7F040F83EC310"
    "10"
    "031BC0410FAFF9F0004010133A089FFEF7BE8317A0020FEF010052BA04107E100F821C2F41F44F4EF7B000F02E41F8"
    "2F"
    "380830FE08A1F707FF82EC7F42E81004041103E8307B13D0FDFF8F830F9FC5FFCD7E040F410FFFB9F423750860C11C"
    "5F"
    "FA144EC0080F02DC0F420820450790020BCF80EFFFBCEC4FBFF4200AFC00C02060C004303EF81FFA104107E4117AF0"
    "1F"
    "81202FC1E44143FFE206EB3E881BB13F13920403FF7A000144102E7FFC2143E7FF4AF3F13F07E181DC317E240F4500"
    "30"
    "3F2DDDCF1E1513E3EF15E8DC1309E50AEE03EFDC17081706FD03E6ECE4F30EBD1909051906E90CE806EB0B19E719EF"
    "FB"
    "F10D0DF1DC0CF6F1F4F8FEFBE9F9550E2107FCDCCBDFE9F4F7EE1AF8142115F910002AF2F5FF141ADA220AECFE040C"
    "EF"
    "0B29EB201930F2D3E401E5DEEFF4DDEA17F1FE141217F81C36050109F8F61F02DD19F90310C7F40208E9052C3942F8"
    "FF"
    "F2CCF9FDF83CFA12DC091C0D02F00411F5281E40D7F92DBA11D73D04C10BFD13E617110AF3ED05F6CFE705E0F70E1F"
    "F8"
    "0533FC120C002CE81FF52638190FE3FED6F0FBBB23E6F408EF32220B13DD27F007E5FA00D72614F0E302210707EC11"
    "1E"
    "070E2A032DF91DE3FCE800F1F9F2F7FE170101180412CBD1E90019F2011522DAEAED13F8E5F425DCEF24E01CE614E7"
    "DC"
    "EC01F2F4F914F4010107ED26E2E9DF0BF5F007EA07FAFBC6D7E607FAFCFD270DFD0D17FC4EF0EE00071AECDE09F8F2"
    "15"
    "E113F80209CCF308D7E6251ECE0EDFED0CC9F4050B2714F61BF703F0EBF104010DEBFBF21AFC1BF01823FEDEFAF7F8"
    "07"
    "E3F3020AEB01FE19EEE8E90D00E5FAED1EFDF628E5F0E6F0FC13F4FB05FB0B09EA0A0E08EE13293212E90CE4FEF223"
    "F4"
    "FF030BEBED1B402ED2F6171102BC0CF9E9F335ED0C01FAF0FEFAE41DF0050A162C11171CD90BEE211218EDFAFA0F03"
    "F4"
    "171412F319D60B01FAEE1F2823F0D6EF12D6DFEAFBFC170DECDA06E7CED500031E";

constexpr char const* kKatMessage =
    "D81C4D8D734FCBFBEADE3D3F8A039FAA2A2C9957E835AD55B22E75BF57BB556AC8";

constexpr char const* kKatSignature =
    "3933B3C07507E4201748494D832B6EE2A6C93BFF9B0EE343B550D1F85A3D0DE0D704C6D178429513090765843D1E46"
    "0D"
    "17A527D2BCA405BD55BBC7DA09A8C620BE0AF4A767D9DB96B80F55E466676751EAABA7B93B86D71132DAA0EB376782"
    "B9"
    "EEE37519CE10FDD33FE9F29312C31D8736206D165CF4C528AA3DDC017845E1F0DD5B0A44FF961C42D874A95533E5B4"
    "38"
    "982F524CA954D87533BFBE42C63FF2ABC77A34C79DB55A99171BBCB72C842A6530AF2F753F0C34AC632F9F1E7949F0"
    "BF"
    "6C67665B27722A8857D626B6FF1A136D923A39F4069B7477FF946E5247A6627791D49B59EDC9E2525A860E6E9828D1"
    "8F"
    "64A9F17222E8166A02453859BBDA0B8186D8C9928BB571E4146401D7430E225904673AD21CCAC54C146C248A1DD69A"
    "B6"
    "491E901D6D71B152155BE97DE057F3916A3F1B4273308C29B2F4D9697167B90681B1583ED930A71E990467DEA36813"
    "4B"
    "ECEEBD597F9BEC922E816F1B0570D728F4AE0464C1F797657F87A4E52DCDCAEB9272662EA66D7C6CD8781B31AF555A"
    "D9"
    "3F5F65E75816CB8DC306BB67E592B5261BACA7C509629EA2AF8ABB80CBA89EE535B76DFD9CCBBE3BF48F2BC8AA34B2"
    "6E"
    "1103291053F5CB8DE3A45AFA5A76DF8B2122ED2C82FBCF2259290D41A14F86B12F35F5D49762B34CFF13EE7E42EDEC"
    "70"
    "201D7F37C33316288FA3078E36E58108865C3CFE263D563692043DECC62F3426F86061285B7B1B336F56FF41BB65E9"
    "CD"
    "6D9B92FD90F864AA1C923CB8C755F5CDE1770D862595427149D7721AAAB5D194AEA9ACDECA15BE43CBA6A62B5A3390"
    "9E"
    "9FC4DA1C5814FBD7CD6A2FA572E318B42C6C319140B86E66392580A11A2B431F44C1F9270E4F7B2490F3B325A9977A"
    "71"
    "A575915636635B9969DBD6D220B24C3D99CEBBBD834B88222BD08C3ABE124E8000000000000000000000";

// SHA-512Half of the public key generateKeyPair(KeyType::Falcon, testSeed()) makes. The same value
// comes from falcon_keys.c built for x86-64 and for arm64 with liboqs's SHA-3 in place of OpenSSL,
// and from liboqs's crypto_sign_keypair given the 48-byte keygen seed
// 68DC67934BD02718BCEC8544A58FD3D36F39365C7BB5BBAD77067E5B4ED129F02227E83337617C3488F6131F42198D57
// (the harness quantum-signatures/harness/falcon-kat in the owner's sandbox), so it pins key
// generation's emulated floating point across CPUs.
constexpr char const* kSeededPublicKeyHash =
    "0415C929CDCA57C24F0B33C35A9B21D51EB7F524C196ED2457DA2475C823A0DE";

Blob
unhex(char const* hex)
{
    auto const blob = strUnHex(std::string(hex));
    EXPECT_TRUE(blob.has_value());
    return blob.value_or(Blob{});
}

Seed
testSeed()
{
    std::array<std::uint8_t, 16> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<std::uint8_t>(i);
    return Seed{makeSlice(bytes)};
}

Rules
makeRules(bool falcon)
{
    // Rules keeps a reference to its presets, so they must outlive it.
    static std::unordered_set<uint256, beast::Uhash<>> const kWithFalcon{featureQuantumFalcon};
    static std::unordered_set<uint256, beast::Uhash<>> const kWithoutFalcon;
    return Rules{falcon ? kWithFalcon : kWithoutFalcon};
}

// Sets a floating-point rounding mode and restores the old one on scope exit.
class RoundingModeGuard
{
    int const saved_;

public:
    explicit RoundingModeGuard(int mode) : saved_(std::fegetround())
    {
        EXPECT_EQ(std::fesetround(mode), 0);
    }

    ~RoundingModeGuard()
    {
        std::fesetround(saved_);
    }

    RoundingModeGuard(RoundingModeGuard const&) = delete;
    RoundingModeGuard&
    operator=(RoundingModeGuard const&) = delete;
};

}  // namespace

TEST(FalconTest, sizes_and_key_type)
{
    EXPECT_EQ(PublicKey::kFalconSize, 897u);
    EXPECT_EQ(PublicKey::kFalconSignatureSize, 666u);
    EXPECT_EQ(SecretKey::kFalconSize, 1281u);
    EXPECT_EQ(keyTypeFromString("falcon"), KeyType::Falcon);
    EXPECT_EQ(std::string(to_string(KeyType::Falcon)), "falcon");
    EXPECT_EQ(static_cast<int>(KeyType::Falcon), 5);

    auto const [pk, sk] = randomKeyPair(KeyType::Falcon);
    EXPECT_EQ(pk.size(), PublicKey::kFalconSize);
    EXPECT_EQ(sk.size(), SecretKey::kFalconSize);
    EXPECT_EQ(pk.data()[0], 0x09);
    EXPECT_EQ(sk.data()[0], 0x59);
    EXPECT_EQ(publicKeyType(pk), KeyType::Falcon);

    // 897 bytes with another first byte is not a Falcon key.
    Blob bytes(pk.begin(), pk.end());
    bytes[0] = 0x0A;
    EXPECT_FALSE(publicKeyType(makeSlice(bytes)).has_value());
    bytes.resize(PublicKey::kFalconSize - 1);
    bytes[0] = 0x09;
    EXPECT_FALSE(publicKeyType(makeSlice(bytes)).has_value());
}

TEST(FalconTest, sign_and_verify)
{
    for (bool const seeded : {false, true})
    {
        SCOPED_TRACE(seeded ? "seeded" : "random");
        auto const [pk, sk] =
            seeded ? generateKeyPair(KeyType::Falcon, testSeed()) : randomKeyPair(KeyType::Falcon);
        EXPECT_EQ(derivePublicKey(KeyType::Falcon, sk), pk);

        std::string const message = "a message to sign";
        auto const sig = sign(pk, sk, makeSlice(message));
        ASSERT_EQ(sig.size(), PublicKey::kFalconSignatureSize);
        EXPECT_EQ(sig.data()[0], 0x39);
        EXPECT_TRUE(verify(pk, makeSlice(message), sig));

        std::string const other = "another message";
        EXPECT_FALSE(verify(pk, makeSlice(other), sig));

        Buffer flipped(sig.data(), sig.size());
        flipped.data()[100] ^= 0x01;
        EXPECT_FALSE(verify(pk, makeSlice(message), flipped));

        auto const otherKey = randomKeyPair(KeyType::Falcon).first;
        EXPECT_FALSE(verify(otherKey, makeSlice(message), sig));

        // Digest signing signs the 32 digest bytes as the message.
        auto const digest = sha512Half(makeSlice(message));
        auto const digestSig = signDigest(pk, sk, digest);
        ASSERT_EQ(digestSig.size(), PublicKey::kFalconSignatureSize);
        EXPECT_TRUE(verifyDigest(pk, digest, digestSig));
        EXPECT_FALSE(verifyDigest(pk, sha512Half(makeSlice(other)), digestSig));
    }
}

TEST(FalconTest, nist_known_answer)
{
    auto const pkBytes = unhex(kKatPublicKey);
    auto const skBytes = unhex(kKatSecretKey);
    auto const message = unhex(kKatMessage);
    auto const sig = unhex(kKatSignature);
    ASSERT_EQ(pkBytes.size(), PublicKey::kFalconSize);
    ASSERT_EQ(skBytes.size(), SecretKey::kFalconSize);
    ASSERT_EQ(sig.size(), PublicKey::kFalconSignatureSize);

    PublicKey const pk{makeSlice(pkBytes)};
    SecretKey const sk{makeSlice(skBytes)};
    EXPECT_TRUE(verify(pk, makeSlice(message), makeSlice(sig)));
    EXPECT_EQ(derivePublicKey(KeyType::Falcon, sk), pk);
}

TEST(FalconTest, seeded_key_known_answer)
{
    auto const pk = generateKeyPair(KeyType::Falcon, testSeed()).first;
    EXPECT_EQ(to_string(sha512Half(pk.slice())), kSeededPublicKeyHash);
}

TEST(FalconTest, one_encoding_per_signature)
{
    auto const pkBytes = unhex(kKatPublicKey);
    auto const message = unhex(kKatMessage);
    auto const sig = unhex(kKatSignature);
    PublicKey const pk{makeSlice(pkBytes)};

    // The known-answer signature ends in padding.
    ASSERT_EQ(sig.back(), 0);
    Blob compressed = sig;
    while (!compressed.empty() && compressed.back() == 0)
        compressed.pop_back();
    ASSERT_LT(compressed.size(), PublicKey::kFalconSignatureSize);

    // liboqs accepts the compressed form of the same signature; xrpld does not, so a signature
    // has one encoding and a transaction ID cannot be changed by re-encoding it.
    EXPECT_EQ(
        PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_verify(
            compressed.data(), compressed.size(), message.data(), message.size(), pk.data()),
        0);
    EXPECT_FALSE(verify(pk, makeSlice(message), makeSlice(compressed)));

    // A padding byte that is not zero.
    Blob badPadding = sig;
    badPadding.back() = 0x01;
    EXPECT_FALSE(verify(pk, makeSlice(message), makeSlice(badPadding)));

    // A longer signature.
    Blob longer = sig;
    longer.push_back(0);
    EXPECT_FALSE(verify(pk, makeSlice(message), makeSlice(longer)));
}

TEST(FalconTest, rounding_mode_does_not_change_results)
{
    auto const pkBytes = unhex(kKatPublicKey);
    auto const message = unhex(kKatMessage);
    auto const sig = unhex(kKatSignature);
    PublicKey const katKey{makeSlice(pkBytes)};

    for (int const mode : {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO})
    {
        SCOPED_TRACE(mode);
        RoundingModeGuard const guard(mode);

        auto const [pk, sk] = generateKeyPair(KeyType::Falcon, testSeed());
        EXPECT_EQ(to_string(sha512Half(pk.slice())), kSeededPublicKeyHash);
        EXPECT_TRUE(verify(katKey, makeSlice(message), makeSlice(sig)));

        std::string const text = "signed under a rounding mode";
        auto const fresh = sign(pk, sk, makeSlice(text));
        EXPECT_TRUE(verify(pk, makeSlice(text), fresh));
    }
}

TEST(FalconTest, refuses_bad_secret_keys)
{
    auto const sk = randomSecretKey(KeyType::Falcon);
    Blob bytes(sk.begin(), sk.end());

    // A changed header byte.
    bytes[0] = 0x58;
    SecretKey const badHeader{makeSlice(bytes)};
    EXPECT_THROW(derivePublicKey(KeyType::Falcon, badHeader), std::invalid_argument);
    EXPECT_FALSE(tryDerivePublicKey(KeyType::Falcon, badHeader).has_value());

    // Random bytes with a good header: F does not give a G that fits.
    auto const random = randomSecretKey(KeyType::Ed25519);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = random.data()[i % random.size()] ^ static_cast<std::uint8_t>(i);
    bytes[0] = 0x59;
    SecretKey const notAKey{makeSlice(bytes)};
    EXPECT_THROW(derivePublicKey(KeyType::Falcon, notAKey), std::invalid_argument);
    EXPECT_FALSE(tryDerivePublicKey(KeyType::Falcon, notAKey).has_value());

    // A 32-byte secret for a Falcon key.
    EXPECT_FALSE(tryDerivePublicKey(KeyType::Falcon, random).has_value());
    EXPECT_THROW(
        sign(randomKeyPair(KeyType::Falcon).first, random, makeSlice(std::string("m"))),
        std::invalid_argument);

    // A Falcon secret for a 32-byte key type.
    EXPECT_FALSE(tryDerivePublicKey(KeyType::Ed25519, sk).has_value());
    EXPECT_FALSE(tryDerivePublicKey(KeyType::Secp256k1, sk).has_value());
}

TEST(FalconTest, key_value_semantics)
{
    auto const [pk, sk] = randomKeyPair(KeyType::Falcon);
    auto const small = randomKeyPair(KeyType::Ed25519);

    PublicKey copy = pk;
    EXPECT_EQ(copy, pk);
    copy = small.first;
    EXPECT_EQ(copy, small.first);
    EXPECT_NE(copy, pk);
    EXPECT_EQ(copy.size(), 33u);

    SecretKey skCopy = sk;
    EXPECT_EQ(skCopy.size(), SecretKey::kFalconSize);
    EXPECT_EQ(derivePublicKey(KeyType::Falcon, skCopy), pk);

    SecretKey moved = std::move(skCopy);
    EXPECT_EQ(derivePublicKey(KeyType::Falcon, moved), pk);

    skCopy = small.second;
    EXPECT_EQ(skCopy.size(), SecretKey::kSize);
    moved.swap(skCopy);
    EXPECT_EQ(moved.size(), SecretKey::kSize);
    EXPECT_EQ(derivePublicKey(KeyType::Falcon, skCopy), pk);
}

TEST(FalconTest, base58_tokens)
{
    auto const [pk, sk] = randomKeyPair(KeyType::Falcon);

    for (auto const type : {TokenType::NodePublic, TokenType::AccountPublic})
    {
        auto const text = toBase58(type, pk);
        EXPECT_LE(text.size(), b58_ref::detail::maxTokenChars(type));
        EXPECT_EQ(parseBase58<PublicKey>(type, text), pk);
    }
    for (auto const type : {TokenType::NodePrivate, TokenType::AccountSecret})
    {
        auto const text = toBase58(type, sk);
        EXPECT_LE(text.size(), b58_ref::detail::maxTokenChars(type));
        auto const parsed = parseBase58<SecretKey>(type, text);
        ASSERT_TRUE(parsed.has_value());
        EXPECT_EQ(derivePublicKey(KeyType::Falcon, *parsed), pk);
    }

    // The largest payloads encode within the bounds.
    Blob const largestPublic(PublicKey::kFalconSize, 0xFF);
    Blob const largestSecret(SecretKey::kFalconSize, 0xFF);
    EXPECT_LE(
        encodeBase58Token(TokenType::NodePublic, largestPublic.data(), largestPublic.size()).size(),
        b58_ref::detail::maxTokenChars(TokenType::NodePublic));
    EXPECT_LE(
        encodeBase58Token(TokenType::NodePrivate, largestSecret.data(), largestSecret.size())
            .size(),
        b58_ref::detail::maxTokenChars(TokenType::NodePrivate));

    // A text over the bound does not decode, with either codec.
    std::string const tooLong(b58_ref::detail::maxTokenChars(TokenType::NodePublic) + 1, 'r');
    EXPECT_TRUE(decodeBase58Token(tooLong, TokenType::NodePublic).empty());
    EXPECT_TRUE(b58_ref::decodeBase58Token(tooLong, TokenType::NodePublic).empty());
}

TEST(FalconTest, enabled_public_key_type)
{
    auto const falconKey = randomKeyPair(KeyType::Falcon).first;
    auto const secpKey = randomKeyPair(KeyType::Secp256k1).first;

    EXPECT_FALSE(enabledPublicKeyType(falconKey.slice(), makeRules(false)).has_value());
    EXPECT_EQ(enabledPublicKeyType(falconKey.slice(), makeRules(true)), KeyType::Falcon);
    EXPECT_EQ(enabledPublicKeyType(secpKey.slice(), makeRules(false)), KeyType::Secp256k1);
    EXPECT_EQ(enabledPublicKeyType(secpKey.slice(), makeRules(true)), KeyType::Secp256k1);
}

// Each gate function refuses a Falcon key without QuantumFalcon, whatever Quantum, QuantumUOV and
// OnChainManifests are, and does not take QuantumFalcon for Quantum: a Dilithium key stays refused.
TEST(FalconTest, gate_functions_follow_quantum_falcon)
{
    static std::unordered_set<uint256, beast::Uhash<>> const kOthers{
        featureQuantum, featureQuantumUOV, featureOnChainManifests};
    static std::unordered_set<uint256, beast::Uhash<>> const kFalconOnly{featureQuantumFalcon};
    Rules const others{kOthers};
    Rules const falconOnly{kFalconOnly};

    auto const falcon = randomKeyPair(KeyType::Falcon).first;
    auto const dilithium = randomKeyPair(KeyType::Dilithium).first;

    EXPECT_FALSE(enabledPublicKeyType(falcon.slice(), others).has_value());
    EXPECT_EQ(enabledPublicKeyType(falcon.slice(), falconOnly), KeyType::Falcon);
    EXPECT_FALSE(enabledPublicKeyType(dilithium.slice(), falconOnly).has_value());
    // The overload without rules accepts no post-quantum key.
    EXPECT_FALSE(enabledPublicKeyType(falcon.slice()).has_value());

    EXPECT_FALSE(validatorMasterKeyEnabled(falcon.slice(), others));
    EXPECT_TRUE(validatorMasterKeyEnabled(falcon.slice(), falconOnly));
    EXPECT_FALSE(validatorMasterKeyEnabled(dilithium.slice(), falconOnly));

    EXPECT_FALSE(validatorMasterKeyEnabled(falcon.slice(), true, true));
    EXPECT_FALSE(validatorMasterKeyEnabled(falcon.slice(), true, true, false, false, false));
    EXPECT_TRUE(validatorMasterKeyEnabled(falcon.slice(), false, false, true, false, false));
    EXPECT_FALSE(validatorMasterKeyEnabled(dilithium.slice(), false, false, true, false, false));
    EXPECT_TRUE(validatorMasterKeyEnabled(dilithium.slice(), true, false, false, false, false));

    // A list holds a Falcon manifest to its own bound with QuantumFalcon and no Quantum.
    EXPECT_EQ(kMaxFalconManifestBytes, 3278u);
    EXPECT_EQ(
        maxListedValidatorManifestBytes(false, false, false, false), kMaxClassicalManifestBytes);
    EXPECT_EQ(maxListedValidatorManifestBytes(false, true, false, false), kMaxFalconManifestBytes);
    EXPECT_EQ(
        maxListedValidatorManifestBytes(true, false, false, false), kMaxDilithiumManifestBytes);
    EXPECT_EQ(
        maxListedValidatorManifestBytes(true, true, false, false), kMaxDilithiumManifestBytes);
}

}  // namespace xrpl
