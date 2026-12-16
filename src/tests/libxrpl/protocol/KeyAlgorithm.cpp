#include <xrpl/protocol/KeyAlgorithm.h>

#include <xrpl/basics/Slice.h>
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

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

/**
 * The rule that publicKeyType() had before the table: 33 bytes, and a first
 * byte of 0xED (Ed25519) or of 0x02 or 0x03 (secp256k1); or 897 bytes and a
 * first byte of 0x09 (Falcon).
 */
std::optional<KeyType>
typeBeforeTable(Slice const& slice)
{
    if (slice.size() == 33)
    {
        if (slice[0] == 0xED)
            return KeyType::Ed25519;
        if (slice[0] == 0x02 || slice[0] == 0x03)
            return KeyType::Secp256k1;
    }
    else if (slice.size() == 897 && slice[0] == 0x09)
    {
        return KeyType::Falcon;
    }
    return std::nullopt;
}

constexpr auto kEveryRole = KeyRole::Account | KeyRole::ValidatorMaster |
    KeyRole::ValidatorSigning | KeyRole::PublisherKey | KeyRole::NodeIdentity;

}  // namespace

TEST(KeyAlgorithm, each_header_is_in_one_row_only)
{
    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        ASSERT_FALSE(row.headers.empty());
        for (auto const header : row.headers)
        {
            std::size_t matches = 0;
            for (auto const& other : kKeyAlgorithms)
            {
                if (other.publicKeySize != row.publicKeySize)
                    continue;
                for (auto const otherHeader : other.headers)
                    matches += otherHeader == header ? 1 : 0;
            }
            EXPECT_EQ(matches, 1u);

            std::vector<std::uint8_t> key(row.publicKeySize, 0);
            key[0] = header;
            EXPECT_EQ(keyAlgorithmOf(makeSlice(key)), &row);
        }
        EXPECT_EQ(keyAlgorithm(row.type), &row);
    }
}

TEST(KeyAlgorithm, recognition_is_the_rule_before_the_table)
{
    EXPECT_EQ(keyAlgorithmOf(Slice{}), nullptr);
    EXPECT_FALSE(publicKeyType(Slice{}));

    for (std::size_t const size : {1u, 32u, 33u, 34u, 64u, 65u, 896u, 897u, 898u})
    {
        for (unsigned first = 0; first != 256; ++first)
        {
            std::vector<std::uint8_t> key(size, 0);
            key[0] = static_cast<std::uint8_t>(first);
            auto const slice = makeSlice(key);
            SCOPED_TRACE(std::to_string(size) + " bytes, first byte " + std::to_string(first));

            auto const expected = typeBeforeTable(slice);
            EXPECT_EQ(publicKeyType(slice), expected);

            auto const* const row = keyAlgorithmOf(slice);
            ASSERT_EQ(row != nullptr, expected.has_value());
            if (row != nullptr && expected.has_value())
            {
                EXPECT_EQ(row->type, *expected);
            }
        }
    }
}

TEST(KeyAlgorithm, row_data)
{
    auto const* const secp256k1 = keyAlgorithm(KeyType::Secp256k1);
    ASSERT_NE(secp256k1, nullptr);
    EXPECT_EQ(secp256k1->publicKeySize, 33u);
    EXPECT_EQ(secp256k1->minSignatureSize, 64u);
    EXPECT_EQ(secp256k1->maxSignatureSize, 72u);
    EXPECT_EQ(secp256k1->amendment, nullptr);

    auto const* const ed25519 = keyAlgorithm(KeyType::Ed25519);
    ASSERT_NE(ed25519, nullptr);
    EXPECT_EQ(ed25519->publicKeySize, 33u);
    EXPECT_EQ(ed25519->minSignatureSize, 64u);
    EXPECT_EQ(ed25519->maxSignatureSize, 64u);
    EXPECT_EQ(ed25519->amendment, nullptr);

    auto const* const falcon = keyAlgorithm(KeyType::Falcon);
    ASSERT_NE(falcon, nullptr);
    EXPECT_EQ(falcon->publicKeySize, 897u);
    ASSERT_EQ(falcon->headers.size(), 1u);
    EXPECT_EQ(falcon->headers[0], 0x09);
    EXPECT_EQ(falcon->minSignatureSize, 666u);
    EXPECT_EQ(falcon->maxSignatureSize, 666u);
    EXPECT_EQ(falcon->amendment, &featureQuantumFalcon);

    // A SecretKey of the Falcon row holds 1281 bytes. A SecretKey of each other row holds 32.
    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        std::size_t const expected = row.type == KeyType::Falcon ? 1281u : 32u;
        EXPECT_EQ(row.secretKeySize, expected);
        EXPECT_EQ(
            generateKeyPair(row.type, generateSeed("masterpassphrase")).second.size(), expected);
    }
    EXPECT_EQ(randomSecretKey().size(), 32u);
    static_assert(isSecretKeySize(32));
    static_assert(isSecretKeySize(1281));
    static_assert(!isSecretKeySize(0));
    static_assert(!isSecretKeySize(31));
    static_assert(!isSecretKeySize(33));

    // A move of a SecretKey is a copy: the source keeps its bytes.
    {
        auto const expected = randomSecretKey();
        // NOLINTNEXTLINE(misc-const-correctness) a const source cannot show a move
        SecretKey source = expected;
        // NOLINTNEXTLINE(performance-move-const-arg) the test shows that a move is a copy
        SecretKey const target = std::move(source);
        // NOLINTNEXTLINE(bugprone-use-after-move): the source keeps its bytes
        EXPECT_EQ(source.toString(), expected.toString());
        EXPECT_EQ(target.toString(), expected.toString());
    }

    EXPECT_EQ(keyAlgorithm(static_cast<KeyType>(99)), nullptr);
}

TEST(KeyAlgorithm, key_type_names)
{
    for (auto const& row : kKeyAlgorithms)
    {
        EXPECT_EQ(keyTypeFromString(to_string(row.type)), row.type);
    }
    EXPECT_STREQ(to_string(KeyType::Secp256k1), "secp256k1");
    EXPECT_STREQ(to_string(KeyType::Ed25519), "ed25519");
    EXPECT_FALSE(keyTypeFromString(""));
    EXPECT_FALSE(keyTypeFromString("Secp256k1"));
    EXPECT_FALSE(keyTypeFromString("ed25519 "));
    EXPECT_STREQ(to_string(static_cast<KeyType>(99)), "INVALID");
}

TEST(KeyAlgorithm, enabled_sets)
{
    auto const always = EnabledAlgorithms::alwaysEnabled();
    auto const compiled = EnabledAlgorithms::compiled();
    auto const fromRules = EnabledAlgorithms{Rules{std::unordered_set<UInt256, beast::Uhash<>>{}}};

    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        EXPECT_EQ(always.contains(row), row.amendment == nullptr);
        EXPECT_TRUE(compiled.contains(row));
        EXPECT_EQ(fromRules.contains(row), row.amendment == nullptr);
    }

    EXPECT_FALSE(EnabledAlgorithms{}.contains(kKeyAlgorithms[0]));

    // A copy of a row is not an element of the table.
    auto const copy = kKeyAlgorithms[0];
    EXPECT_FALSE(compiled.contains(copy));
    EXPECT_EQ(maxSignatureSize(EnabledAlgorithms{}), 0u);
    EXPECT_EQ(maxPublicKeySize(EnabledAlgorithms{}), 0u);

    static_assert(maxSignatureSize(EnabledAlgorithms::alwaysEnabled()) == 72);
    static_assert(maxPublicKeySize(EnabledAlgorithms::alwaysEnabled()) == 33);
    EXPECT_EQ(maxSignatureSize(compiled), 666u);
    EXPECT_EQ(maxPublicKeySize(compiled), 897u);
}

TEST(KeyAlgorithm, gate_checks_role_and_set)
{
    auto const seed = generateSeed("masterpassphrase");
    auto const secp256k1 = generateKeyPair(KeyType::Secp256k1, seed).first;
    auto const ed25519 = generateKeyPair(KeyType::Ed25519, seed).first;
    auto const compiled = EnabledAlgorithms::compiled();

    // secp256k1 has every role.
    for (auto const role : {
             KeyRole::Account,
             KeyRole::ValidatorMaster,
             KeyRole::ValidatorSigning,
             KeyRole::PublisherKey,
             KeyRole::NodeIdentity,
         })
    {
        EXPECT_EQ(keyAlgorithmFor(secp256k1, role, compiled), keyAlgorithm(KeyType::Secp256k1));
    }

    // Ed25519 does not sign validations or proposals, and is not a node identity.
    for (auto const role : {KeyRole::Account, KeyRole::ValidatorMaster, KeyRole::PublisherKey})
        EXPECT_EQ(keyAlgorithmFor(ed25519, role, compiled), keyAlgorithm(KeyType::Ed25519));
    for (auto const role : {KeyRole::ValidatorSigning, KeyRole::NodeIdentity})
        EXPECT_EQ(keyAlgorithmFor(ed25519, role, compiled), nullptr);
    EXPECT_EQ(
        keyAlgorithmFor(ed25519, KeyRole::ValidatorSigning | KeyRole::NodeIdentity, compiled),
        nullptr);

    // One role of the set is enough.
    EXPECT_EQ(
        keyAlgorithmFor(ed25519, KeyRole::ValidatorSigning | KeyRole::PublisherKey, compiled),
        keyAlgorithm(KeyType::Ed25519));

    // A set without the row refuses the key.
    EXPECT_EQ(keyAlgorithmFor(secp256k1, kEveryRole, EnabledAlgorithms{}), nullptr);
    EXPECT_EQ(keyAlgorithmFor(ed25519, kEveryRole, EnabledAlgorithms{}), nullptr);

    // Bytes that no row matches.
    std::array<std::uint8_t, 33> const unknown{0x04};
    EXPECT_EQ(keyAlgorithmFor(makeSlice(unknown), kEveryRole, compiled), nullptr);

    // The query is true exactly when there is an algorithm.
    EXPECT_TRUE(isKeyAllowed(secp256k1, KeyRole::ValidatorSigning, compiled));
    EXPECT_FALSE(isKeyAllowed(ed25519, KeyRole::ValidatorSigning, compiled));
    EXPECT_FALSE(isKeyAllowed(makeSlice(unknown), kEveryRole, compiled));
}

TEST(KeyAlgorithm, falcon_roles_need_quantum_falcon)
{
    auto const falcon = generateKeyPair(KeyType::Falcon, generateSeed("masterpassphrase")).first;
    std::unordered_set<UInt256, beast::Uhash<>> const noPresets{};
    std::unordered_set<UInt256, beast::Uhash<>> const falconPresets{featureQuantumFalcon};
    Rules const noRules{noPresets};
    Rules const falconRules{falconPresets};

    // Falcon has every role, in a set that has its row.
    for (auto const role : {
             KeyRole::Account,
             KeyRole::ValidatorMaster,
             KeyRole::ValidatorSigning,
             KeyRole::PublisherKey,
             KeyRole::NodeIdentity,
         })
    {
        EXPECT_TRUE(isKeyAllowed(falcon, role, falconRules));
        EXPECT_TRUE(isKeyAllowed(falcon, role, EnabledAlgorithms::compiled()));
        EXPECT_FALSE(isKeyAllowed(falcon, role, noRules));
        EXPECT_FALSE(isKeyAllowed(falcon, role, EnabledAlgorithms::alwaysEnabled()));
    }

    // The 897-byte size with another first byte, and one byte shorter or longer, match no row.
    std::vector<std::uint8_t> otherHeader(897, 0);
    otherHeader[0] = 0x0A;
    EXPECT_FALSE(isKeyAllowed(makeSlice(otherHeader), kEveryRole, falconRules));
    for (std::size_t const size : {896u, 898u})
    {
        std::vector<std::uint8_t> bytes(size, 0);
        bytes[0] = 0x09;
        EXPECT_FALSE(isKeyAllowed(makeSlice(bytes), kEveryRole, falconRules));
    }

    // featureQuantumFalcon raises the largest key and signature of the set.
    EXPECT_EQ(maxPublicKeySize(noRules), 33u);
    EXPECT_EQ(maxSignatureSize(noRules), 72u);
    EXPECT_EQ(maxPublicKeySize(falconRules), 897u);
    EXPECT_EQ(maxSignatureSize(falconRules), 666u);
}

TEST(KeyAlgorithm, public_key_type_takes_the_rules)
{
    auto const seed = generateSeed("masterpassphrase");
    std::unordered_set<UInt256, beast::Uhash<>> const noPresets{};
    std::unordered_set<UInt256, beast::Uhash<>> const falconPresets{featureQuantumFalcon};
    Rules const noRules{noPresets};
    Rules const falconRules{falconPresets};

    for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519, KeyType::Falcon})
    {
        SCOPED_TRACE(to_string(type));
        auto const pk = generateKeyPair(type, seed).first;

        EXPECT_EQ(publicKeyType(pk), type);
        EXPECT_EQ(publicKeyType(pk.slice(), falconRules), type);
        if (type == KeyType::Falcon)
        {
            EXPECT_FALSE(publicKeyType(pk.slice(), noRules));
        }
        else
        {
            EXPECT_EQ(publicKeyType(pk.slice(), noRules), type);
        }
    }

    // Bytes that no row matches have no type under any rules.
    std::array<std::uint8_t, 33> const unknown{0x04};
    EXPECT_FALSE(publicKeyType(makeSlice(unknown), noRules));
    EXPECT_FALSE(publicKeyType(makeSlice(unknown), falconRules));
    EXPECT_FALSE(publicKeyType(Slice{}, falconRules));
}

TEST(KeyAlgorithm, base58_round_trip_per_row)
{
    auto const seed = generateSeed("masterpassphrase");
    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        auto const pk = generateKeyPair(row.type, seed).first;
        for (auto const type : {TokenType::NodePublic, TokenType::AccountPublic})
        {
            auto const parsed = parseBase58<PublicKey>(type, toBase58(type, pk));
            ASSERT_TRUE(parsed);
            EXPECT_EQ(*parsed, pk);
        }
    }
}

TEST(KeyAlgorithm, account_row_makes_its_key_pair_from_a_seed)
{
    auto const seed = generateSeed("masterpassphrase");

    for (auto const& row : kKeyAlgorithms)
    {
        if (!intersects(row.roles, KeyRole::Account))
            continue;

        SCOPED_TRACE(to_string(row.type));
        ASSERT_NE(row.operations->keyPairFromSeed, nullptr);

        auto const [pk, sk] = generateKeyPair(row.type, seed);
        EXPECT_EQ(derivePublicKey(row.type, sk), pk);
    }
}

TEST(KeyAlgorithm, operations_sign_and_verify)
{
    auto const seed = generateSeed("masterpassphrase");
    auto const otherSeed = generateSeed("another passphrase");
    std::string const text = "key algorithm table";
    auto const message = makeSlice(text);
    auto const digest = sha512Half(message);

    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        auto const& operations = *row.operations;
        auto const [pk, sk] = generateKeyPair(row.type, seed);
        auto const otherPk = generateKeyPair(row.type, otherSeed).first;

        EXPECT_EQ(pk.size(), row.publicKeySize);
        EXPECT_EQ(operations.derivePublic(sk), pk);
        EXPECT_EQ(derivePublicKey(row.type, sk), pk);

        // A secp256k1 (RFC 6979) or Ed25519 signature is a function of the key
        // and the message alone. A Falcon signature is randomized.
        bool const deterministic = row.type == KeyType::Secp256k1 || row.type == KeyType::Ed25519;

        auto const sig = operations.signMessage(pk, sk, message);
        ASSERT_FALSE(sig.empty());
        EXPECT_GE(sig.size(), row.minSignatureSize);
        EXPECT_LE(sig.size(), row.maxSignatureSize);
        if (deterministic)
        {
            EXPECT_EQ(sig, sign(pk, sk, message));
        }
        EXPECT_TRUE(verify(pk, message, sign(pk, sk, message)));
        EXPECT_TRUE(operations.verifyMessage(pk, message, sig));
        EXPECT_TRUE(verify(pk, message, sig));
        EXPECT_FALSE(verify(otherPk, message, sig));

        auto changed = sig;
        changed.data()[changed.size() / 2] ^= 0x01;
        EXPECT_FALSE(verify(pk, message, changed));

        // A signature of another size.
        EXPECT_FALSE(verify(pk, message, Slice{sig.data(), sig.size() - 1}));

        EXPECT_EQ(operations.signDigest == nullptr, operations.verifyDigest == nullptr);
        if (operations.signDigest != nullptr)
        {
            auto const digestSig = operations.signDigest(sk, digest);
            EXPECT_GE(digestSig.size(), row.minSignatureSize);
            EXPECT_LE(digestSig.size(), row.maxSignatureSize);
            if (deterministic)
            {
                EXPECT_EQ(digestSig, signDigest(pk, sk, digest));
            }
            EXPECT_TRUE(verifyDigest(pk, digest, signDigest(pk, sk, digest)));
            EXPECT_TRUE(operations.verifyDigest(pk, digest, digestSig, true));
            EXPECT_TRUE(verifyDigest(pk, digest, digestSig));
            EXPECT_FALSE(verifyDigest(otherPk, digest, digestSig));
        }
    }

    // secp256k1 and Falcon sign a digest; Ed25519 signs only a message.
    EXPECT_NE(keyAlgorithm(KeyType::Secp256k1)->operations->signDigest, nullptr);
    EXPECT_EQ(keyAlgorithm(KeyType::Ed25519)->operations->signDigest, nullptr);
    EXPECT_NE(keyAlgorithm(KeyType::Falcon)->operations->signDigest, nullptr);
}

TEST(KeyAlgorithm, public_key_holds_a_key_of_each_row)
{
    static_assert(minPublicKeySize() == 33);

    for (auto const& row : kKeyAlgorithms)
    {
        SCOPED_TRACE(to_string(row.type));
        for (auto const header : row.headers)
        {
            std::vector<std::uint8_t> bytes(row.publicKeySize);
            for (std::size_t i = 0; i != bytes.size(); ++i)
                bytes[i] = static_cast<std::uint8_t>(1 + (i * 7));
            bytes[0] = header;
            auto const input = makeSlice(bytes);

            PublicKey const pk{input};
            EXPECT_EQ(pk.size(), row.publicKeySize);
            EXPECT_EQ(pk.slice(), input);

            PublicKey const same{input};
            EXPECT_EQ(pk, same);
            EXPECT_EQ(beast::Uhash<>{}(pk), beast::Uhash<>{}(same));

            // NOLINTNEXTLINE(misc-const-correctness) a const source cannot show a move
            PublicKey movedFrom{input};
            // NOLINTNEXTLINE(performance-move-const-arg) the test shows that a move is a copy
            PublicKey const moved{std::move(movedFrom)};
            EXPECT_EQ(moved.slice(), input);
            // NOLINTNEXTLINE(bugprone-use-after-move) the test reads the source of the move
            EXPECT_EQ(movedFrom.slice(), input);
        }
    }
}

TEST(KeyAlgorithm, public_key_order_is_the_order_of_the_bytes)
{
    // Two keys for each header of each row: they differ in the last byte.
    std::vector<std::vector<std::uint8_t>> keys;
    for (auto const& row : kKeyAlgorithms)
    {
        for (auto const header : row.headers)
        {
            for (auto const last : {std::uint8_t{0x00}, std::uint8_t{0x01}})
            {
                std::vector<std::uint8_t> bytes(row.publicKeySize, 0);
                bytes.front() = header;
                bytes.back() = last;
                keys.push_back(std::move(bytes));
            }
        }
    }

    for (std::size_t i = 0; i != keys.size(); ++i)
    {
        for (std::size_t j = 0; j != keys.size(); ++j)
        {
            SCOPED_TRACE("keys " + std::to_string(i) + " and " + std::to_string(j));
            PublicKey const lhs{makeSlice(keys[i])};
            PublicKey const rhs{makeSlice(keys[j])};
            EXPECT_EQ(
                lhs < rhs,
                std::lexicographical_compare(
                    keys[i].begin(), keys[i].end(), keys[j].begin(), keys[j].end()));
            EXPECT_EQ(lhs == rhs, keys[i] == keys[j]);
        }
    }
}
