#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/random.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/rngfill.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/tokens.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace xrpl {

class Seed_test : public beast::unit_test::Suite
{
    static bool
    equal(Seed const& lhs, Seed const& rhs)
    {
        return std::equal(lhs.data(), lhs.data() + lhs.size(), rhs.data(), rhs.data() + rhs.size());
    }

public:
    void
    testConstruction()
    {
        testcase("construction");

        {
            std::uint8_t src[16];

            for (std::uint8_t i = 0; i < 64; i++)
            {
                beast::rngfill(src, sizeof(src), defaultPrng());
                Seed const seed({src, sizeof(src)});
                BEAST_EXPECT(memcmp(seed.data(), src, sizeof(src)) == 0);
            }
        }

        for (int i = 0; i < 64; i++)
        {
            UInt128 src;
            beast::rngfill(src.data(), src.size(), defaultPrng());
            Seed const seed(src);
            BEAST_EXPECT(memcmp(seed.data(), src.data(), src.size()) == 0);
        }
    }

    std::string
    testPassphrase(std::string passphrase)
    {
        auto const seed1 = generateSeed(passphrase);
        auto const seed2 = parseBase58<Seed>(toBase58(seed1));

        BEAST_EXPECT(static_cast<bool>(seed2));
        BEAST_EXPECT(equal(seed1, *seed2));  // NOLINT(bugprone-unchecked-optional-access)
        return toBase58(seed1);
    }

    void
    testPassphrase()
    {
        testcase("generation from passphrase");
        BEAST_EXPECT(testPassphrase("masterpassphrase") == "snoPBrXtMeMyMHUVTgbuqAfg1SUTb");
        BEAST_EXPECT(testPassphrase("Non-Random Passphrase") == "snMKnVku798EnBwUfxeSD8953sLYA");
        BEAST_EXPECT(
            testPassphrase("cookies excitement hand public") == "sspUXGrmjQhq6mgc24jiRuevZiwKT");
    }

    void
    testBase58()
    {
        testcase("base58 operations");

        // Success:
        BEAST_EXPECT(parseBase58<Seed>("snoPBrXtMeMyMHUVTgbuqAfg1SUTb"));
        BEAST_EXPECT(parseBase58<Seed>("snMKnVku798EnBwUfxeSD8953sLYA"));
        BEAST_EXPECT(parseBase58<Seed>("sspUXGrmjQhq6mgc24jiRuevZiwKT"));

        // Failure:
        BEAST_EXPECT(!parseBase58<Seed>(""));
        BEAST_EXPECT(!parseBase58<Seed>("sspUXGrmjQhq6mgc24jiRuevZiwK"));
        BEAST_EXPECT(!parseBase58<Seed>("sspUXGrmjQhq6mgc24jiRuevZiwKTT"));
        BEAST_EXPECT(!parseBase58<Seed>("sspOXGrmjQhq6mgc24jiRuevZiwKT"));
        BEAST_EXPECT(!parseBase58<Seed>("ssp/XGrmjQhq6mgc24jiRuevZiwKT"));
    }

    void
    testRandom()
    {
        testcase("random generation");

        for (int i = 0; i < 32; i++)
        {
            auto const seed1 = randomSeed();
            auto const seed2 = parseBase58<Seed>(toBase58(seed1));

            BEAST_EXPECT(static_cast<bool>(seed2));
            BEAST_EXPECT(equal(seed1, *seed2));  // NOLINT(bugprone-unchecked-optional-access)
        }
    }

    // Sign with pk/sk, then check that the signature verifies and that a
    // wrong message, a wrong key, and a changed signature all fail.
    void
    checkSigning(PublicKey const& pk, SecretKey const& sk, PublicKey const& otherPublicKey)
    {
        std::string const message1 = "http://www.xrpl.org";
        std::string const message2 = "https://www.xrpl.org";

        auto sig = sign(pk, sk, makeSlice(message1));
        BEAST_EXPECT(!sig.empty());
        BEAST_EXPECT(verify(pk, makeSlice(message1), sig));
        BEAST_EXPECT(!verify(pk, makeSlice(message2), sig));

        BEAST_EXPECT(!verify(otherPublicKey, makeSlice(message1), sig));

        if (auto ptr = sig.data())
            ptr[sig.size() / 2]++;
        BEAST_EXPECT(!verify(pk, makeSlice(message1), sig));
    }

    void
    testNodeKeypair(
        KeyType type,
        std::string const& expectPublic,
        std::string const& expectSecret,
        std::string const& expectNodeID)
    {
        testcase(
            std::string("Node keypair generation & signing (") +
            (type == KeyType::Secp256k1 ? "secp256k1" : "ed25519") + ")");

        auto const sk = generateSecretKey(type, generateSeed("masterpassphrase"));
        auto const pk = derivePublicKey(type, sk);

        BEAST_EXPECT(toBase58(TokenType::NodePublic, pk) == expectPublic);
        BEAST_EXPECT(toBase58(TokenType::NodePrivate, sk) == expectSecret);
        BEAST_EXPECT(to_string(calcNodeID(pk)) == expectNodeID);
        checkSigning(
            pk,
            sk,
            derivePublicKey(type, generateSecretKey(type, generateSeed("otherpassphrase"))));
    }

    void
    testAccountKeypair(
        KeyType type,
        std::string const& expectAccount,
        std::string const& expectPublic,
        std::string const& expectSecret)
    {
        testcase(
            std::string("Account keypair generation & signing (") +
            (type == KeyType::Secp256k1 ? "secp256k1" : "ed25519") + ")");

        auto const [pk, sk] = generateKeyPair(type, generateSeed("masterpassphrase"));

        BEAST_EXPECT(toBase58(calcAccountID(pk)) == expectAccount);
        BEAST_EXPECT(toBase58(TokenType::AccountPublic, pk) == expectPublic);
        BEAST_EXPECT(toBase58(TokenType::AccountSecret, sk) == expectSecret);
        checkSigning(pk, sk, generateKeyPair(type, generateSeed("otherpassphrase")).first);
    }

    void
    testKeypairGenerationAndSigning()
    {
        testNodeKeypair(
            KeyType::Secp256k1,
            "n94a1u4jAz288pZLtw6yFWVbi89YamiC6JBXPVUj5zmExe5fTVg9",
            "pnen77YEeUd4fFKG7iycBWcwKpTaeFRkW2WFostaATy1DSupwXe",
            "7E59C17D50F5959C7B158FEC95C8F815BF653DC8");
        testNodeKeypair(
            KeyType::Ed25519,
            "nHUeeJCSY2dM71oxM8Cgjouf5ekTuev2mwDpc374aLMxzDLXNmjf",
            "paKv46LztLqK3GaKz1rG2nQGN6M4JLyRtxFBYFTw4wAVHtGys36",
            "AA066C988C712815CC37AF71472B7CBBBD4E2A0A");
        testAccountKeypair(
            KeyType::Secp256k1,
            "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh",
            "aBQG8RQAzjs1eTKFEAQXr2gS4utcDiEC9wmi7pfUPTi27VCahwgw",
            "p9JfM6HHi64m6mvB6v5k7G2b1cXzGmYiCNJf6GHPKvFTWdeRVjh");
        testAccountKeypair(
            KeyType::Ed25519,
            "rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf",
            "aKGheSBjmCsKJVuLNKRAKpZXT6wpk2FCuEZAXJupXgdAxX5THCqR",
            "pwDQjwEhbUBmPuEjFpEG75bFhv2obkCB7NxQsfFxM7xGHBMVPu9");
    }

    void
    testSeedParsing()
    {
        testcase("Parsing");

        // account IDs and node and account public and private
        // keys should not be parsable as seeds.

        auto const node1 = randomKeyPair(KeyType::Secp256k1);

        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::NodePublic, node1.first)));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::NodePrivate, node1.second)));

        auto const node2 = randomKeyPair(KeyType::Ed25519);

        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::NodePublic, node2.first)));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::NodePrivate, node2.second)));

        auto const account1 = generateKeyPair(KeyType::Secp256k1, randomSeed());

        BEAST_EXPECT(!parseGenericSeed(toBase58(calcAccountID(account1.first))));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::AccountPublic, account1.first)));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::AccountSecret, account1.second)));

        auto const account2 = generateKeyPair(KeyType::Ed25519, randomSeed());

        BEAST_EXPECT(!parseGenericSeed(toBase58(calcAccountID(account2.first))));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::AccountPublic, account2.first)));
        BEAST_EXPECT(!parseGenericSeed(toBase58(TokenType::AccountSecret, account2.second)));
    }

    void
    run() override
    {
        testConstruction();
        testPassphrase();
        testBase58();
        testRandom();
        testKeypairGenerationAndSigning();
        testSeedParsing();
    }
};

BEAST_DEFINE_TESTSUITE(Seed, protocol, xrpl);

}  // namespace xrpl
