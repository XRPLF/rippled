#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/manifest.h>
#include <test/unit_test/SuiteJournal.h>
#include <test/unit_test/utils.h>

#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/scope.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/Wallet.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

class Manifest_test : public beast::unit_test::Suite
{
private:
    using Amendments = std::unordered_set<uint256, beast::Uhash<>>;

    /**
     * The amendments of `features` as the set that Rules is built from. Rules keeps a
     * reference to its set, so the caller holds the result while it uses the Rules.
     */
    static Amendments
    amendmentSet(FeatureBitset features)
    {
        Amendments set;
        foreachFeature(features, [&set](uint256 const& feature) { set.insert(feature); });
        return set;
    }

    static PublicKey
    randomNode()
    {
        return derivePublicKey(KeyType::Secp256k1, randomSecretKey());
    }

    static PublicKey
    randomMasterKey()
    {
        return derivePublicKey(KeyType::Ed25519, randomSecretKey());
    }

    static void
    cleanupDatabaseDir(std::filesystem::path const& dbPath)
    {
        using namespace std::filesystem;
        if (!exists(dbPath) || !is_directory(dbPath) || !is_empty(dbPath))
            return;
        remove(dbPath);
    }

    static void
    setupDatabaseDir(std::filesystem::path const& dbPath)
    {
        using namespace std::filesystem;
        if (!exists(dbPath))
        {
            create_directory(dbPath);
            return;
        }

        if (!is_directory(dbPath))
        {
            // someone created a file where we want to put our directory
            Throw<std::runtime_error>("Cannot create directory: " + dbPath.string());
        }
    }
    static std::filesystem::path
    getDatabasePath()
    {
        return std::filesystem::current_path() / "manifest_test_databases";
    }

public:
    Manifest_test()
    {
        try
        {
            setupDatabaseDir(getDatabasePath());
        }
        catch (std::exception const&)  // NOLINT(bugprone-empty-catch)
        {
        }
    }
    ~Manifest_test() override
    {
        try
        {
            cleanupDatabaseDir(getDatabasePath());
        }
        catch (std::exception const&)  // NOLINT(bugprone-empty-catch)
        {
        }
    }

    static std::string
    makeManifestString(
        PublicKey const& pk,
        SecretKey const& sk,
        PublicKey const& spk,
        SecretKey const& ssk,
        int seq)
    {
        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = pk;
        st[sfSigningPubKey] = spk;

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        sign(st, HashPrefix::Manifest, *publicKeyType(spk), ssk);

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        sign(st, HashPrefix::Manifest, *publicKeyType(pk), sk, sfMasterSignature);

        Serializer s;
        st.add(s);

        return base64Encode(std::string(static_cast<char const*>(s.data()), s.size()));
    }

    std::string
    makeRevocationString(SecretKey const& sk, KeyType type, bool invalidSig = false)
    {
        auto const pk = derivePublicKey(type, sk);

        STObject st(sfGeneric);
        st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
        st[sfPublicKey] = pk;

        sign(
            st, HashPrefix::Manifest, type, invalidSig ? randomSecretKey() : sk, sfMasterSignature);
        BEAST_EXPECT(invalidSig ^ verify(st, HashPrefix::Manifest, pk, sfMasterSignature));

        Serializer s;
        st.add(s);

        return base64Encode(std::string(static_cast<char const*>(s.data()), s.size()));
    }

    Manifest
    makeRevocation(SecretKey const& sk, KeyType type, bool invalidSig = false)
    {
        auto const pk = derivePublicKey(type, sk);

        STObject st(sfGeneric);
        st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
        st[sfPublicKey] = pk;

        sign(
            st, HashPrefix::Manifest, type, invalidSig ? randomSecretKey() : sk, sfMasterSignature);
        BEAST_EXPECT(invalidSig ^ verify(st, HashPrefix::Manifest, pk, sfMasterSignature));

        Serializer s;
        st.add(s);

        std::string const m(static_cast<char const*>(s.data()), s.size());
        if (auto r = deserializeManifest(m))
            return std::move(*r);
        Throw<std::runtime_error>("Could not create a revocation manifest");
        return *deserializeManifest(std::string{});  // Silence compiler warning.
    }

    Manifest
    makeManifest(
        SecretKey const& sk,
        KeyType type,
        SecretKey const& ssk,
        KeyType stype,
        int seq,
        bool invalidSig = false)
    {
        auto const pk = derivePublicKey(type, sk);
        auto const spk = derivePublicKey(stype, ssk);

        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = pk;
        st[sfSigningPubKey] = spk;

        sign(st, HashPrefix::Manifest, stype, ssk);
        BEAST_EXPECT(verify(st, HashPrefix::Manifest, spk));

        sign(
            st, HashPrefix::Manifest, type, invalidSig ? randomSecretKey() : sk, sfMasterSignature);
        BEAST_EXPECT(invalidSig ^ verify(st, HashPrefix::Manifest, pk, sfMasterSignature));

        Serializer s;
        st.add(s);

        std::string const m(static_cast<char const*>(s.data()), s.size());
        if (auto r = deserializeManifest(m))
            return std::move(*r);
        Throw<std::runtime_error>("Could not create a manifest");
        return *deserializeManifest(std::string{});  // Silence compiler warning.
    }

    static Manifest
    clone(Manifest const& m)
    {
        Manifest m2(
            std::make_shared<std::string const>(*m.serialized),
            m.masterKey,
            m.signingKey,
            m.sequence,
            m.domain);
        return m2;
    }

    // The manifest of the validator token in testValidatorToken: an Ed25519
    // master key, a secp256k1 signing key and sequence 1.
    static std::string
    tokenManifest()
    {
        return base64Decode(
            "JAAAAAFxIe1FtwmimvGtH2iCcMJqC9gVFKilGfw1/vCxHXXLplc2GnMhAkE1agqXxBwD"
            "wDbID6OMSYuM0FDAlpAgNk8SKFn7MO2fdkcwRQIhAOngu9sAKqXYouJ+l2V0W+sAOkVB"
            "+ZRS6PShlJAfUsXfAiBsVJGesaadOJc/aAZokS1vymGmVrlHPKWX3Yywu6in8HASQKPu"
            "gBD67kMaRFGvmpATHlGKJdvDFlWPYy5AqDedFv5TJa2w0i21eq3MYywLVJZnFOr7C0kw"
            "2AiTzSCjIzditQ8=");
    }

    // Applies a copy of the classical manifest `m`, and fails with the
    // disposition found and the line of the caller when it is not `expected`.
    void
    expectApply(
        ManifestCache& cache,
        Manifest const& m,
        ManifestRateLimitCapPolicy cap,
        ManifestDisposition expected,
        std::source_location const location = std::source_location::current())
    {
        auto const actual = cache.applyManifest(clone(m), cap);
        BEAST_EXPECTS(
            actual == expected,
            to_string(actual) + ", expected " + to_string(expected) + ", at line " +
                std::to_string(location.line()));
    }

    void
    testLoadStore(ManifestCache& m)
    {
        testcase("load/store");

        std::string const dbName("ManifestCacheTestDB");
        {
            jtx::Env env(*this);
            DatabaseCon::Setup setup;
            setup.dataDir = getDatabasePath();
            assert(!setup.useGlobalPragma);

            auto dbCon = makeTestWalletDB(setup, dbName, env.journal);

            auto const getPopulatedManifests =
                [](ManifestCache const& cache) -> std::vector<Manifest const*> {
                std::vector<Manifest const*> result;
                result.reserve(32);
                cache.forEachManifest([&result](Manifest const& man) { result.push_back(&man); });
                return result;
            };
            auto const sort = [](std::vector<Manifest const*> mv) -> std::vector<Manifest const*> {
                std::ranges::sort(mv, [](Manifest const* lhs, Manifest const* rhs) {
                    return *lhs->serialized < *rhs->serialized;
                });
                return mv;
            };
            std::vector<Manifest const*> const inManifests(sort(getPopulatedManifests(m)));

            auto& app = env.app();
            auto unl = std::make_unique<ValidatorList>(
                m, m, env.timeKeeper(), app.config().legacy(Sections::kDatabasePath), env.journal);

            {
                // save should not store untrusted master keys to db
                // except for revocations
                m.save(*dbCon, "ValidatorManifests", [&unl](PublicKey const& pubKey) {
                    return unl->listed(pubKey);
                });

                ManifestCache loaded;

                loaded.load(*dbCon, "ValidatorManifests");

                // check that all loaded manifests are revocations
                std::vector<Manifest const*> const loadedManifests(
                    sort(getPopulatedManifests(loaded)));

                for (auto const& man : loadedManifests)
                    BEAST_EXPECT(man->revoked());
            }
            {
                // save should store all trusted master keys to db
                std::vector<std::string> s1;
                std::vector<std::string> const keys;
                s1.reserve(inManifests.size());

                for (auto const& man : inManifests)
                    s1.push_back(toBase58(TokenType::NodePublic, man->masterKey));
                unl->load({}, s1, keys);

                m.save(*dbCon, "ValidatorManifests", [&unl](PublicKey const& pubKey) {
                    return unl->listed(pubKey);
                });
                ManifestCache loaded;
                loaded.load(*dbCon, "ValidatorManifests");

                // check that the manifest caches are the same
                std::vector<Manifest const*> const loadedManifests(
                    sort(getPopulatedManifests(loaded)));

                if (inManifests.size() == loadedManifests.size())
                {
                    BEAST_EXPECT(
                        std::ranges::equal(
                            inManifests,
                            loadedManifests,
                            [](Manifest const* lhs, Manifest const* rhs) { return *lhs == *rhs; }));
                }
                else
                {
                    fail();
                }
            }
            {
                // load config manifest
                ManifestCache loaded;
                std::vector<std::string> const emptyRevocation;

                std::string const badManifest = "bad manifest";
                BEAST_EXPECT(
                    !loaded.load(*dbCon, "ValidatorManifests", badManifest, emptyRevocation));

                auto const sk = randomSecretKey();
                auto const pk = derivePublicKey(KeyType::Ed25519, sk);
                auto const kp = randomKeyPair(KeyType::Secp256k1);

                std::string const cfgManifest = makeManifestString(pk, sk, kp.first, kp.second, 0);

                BEAST_EXPECT(
                    loaded.load(*dbCon, "ValidatorManifests", cfgManifest, emptyRevocation));
            }
            {
                // load config revocation
                ManifestCache loaded;
                std::string const emptyManifest;

                std::vector<std::string> const badRevocation = {"bad revocation"};
                BEAST_EXPECT(
                    !loaded.load(*dbCon, "ValidatorManifests", emptyManifest, badRevocation));

                auto const sk = randomSecretKey();
                auto const keyType = KeyType::Ed25519;
                auto const pk = derivePublicKey(keyType, sk);
                auto const kp = randomKeyPair(KeyType::Secp256k1);
                std::vector<std::string> const nonRevocation = {
                    makeManifestString(pk, sk, kp.first, kp.second, 0),
                };

                BEAST_EXPECT(
                    !loaded.load(*dbCon, "ValidatorManifests", emptyManifest, nonRevocation));
                BEAST_EXPECT(!loaded.revoked(pk));

                std::vector<std::string> const badSigRevocation = {
                    makeRevocationString(sk, keyType, true),
                };
                BEAST_EXPECT(
                    !loaded.load(*dbCon, "ValidatorManifests", emptyManifest, badSigRevocation));
                BEAST_EXPECT(!loaded.revoked(pk));

                std::vector<std::string> const cfgRevocation = {makeRevocationString(sk, keyType)};
                BEAST_EXPECT(
                    loaded.load(*dbCon, "ValidatorManifests", emptyManifest, cfgRevocation));

                BEAST_EXPECT(loaded.revoked(pk));
            }
        }
        std::filesystem::remove(getDatabasePath() / std::filesystem::path(dbName));
    }

    void
    testLoadMalformed()
    {
        testcase("load skips a malformed manifest");

        std::string const dbName("ManifestMalformedTestDB");
        ScopeExit const removeDb([&dbName] {
            std::error_code ec;
            std::filesystem::remove(getDatabasePath() / std::filesystem::path(dbName), ec);
        });
        {
            jtx::Env const env(*this);
            DatabaseCon::Setup setup;
            setup.dataDir = getDatabasePath();
            assert(!setup.useGlobalPragma);

            auto dbCon = makeTestWalletDB(setup, dbName, env.journal);
            {
                auto db = dbCon->checkoutDb();
                *db << "INSERT INTO ValidatorManifests (RawData) VALUES (X'00010203');";
            }

            ManifestCache loaded;
            loaded.load(*dbCon, "ValidatorManifests");

            std::size_t count = 0;
            loaded.forEachManifest([&count](Manifest const&) { ++count; });
            BEAST_EXPECTS(count == 0, std::to_string(count));
        }
    }

    void
    testGetSignature()
    {
        testcase("getSignature");
        auto const sk = randomSecretKey();
        auto const pk = derivePublicKey(KeyType::Ed25519, sk);
        auto const kp = randomKeyPair(KeyType::Secp256k1);
        auto const m = makeManifest(sk, KeyType::Ed25519, kp.second, KeyType::Secp256k1, 0);

        STObject st(sfGeneric);
        st[sfSequence] = 0;
        st[sfPublicKey] = pk;
        st[sfSigningPubKey] = kp.first;
        Serializer ss;
        ss.add32(HashPrefix::Manifest);
        st.addWithoutSigningFields(ss);
        auto const sig = sign(KeyType::Secp256k1, kp.second, ss.slice());
        BEAST_EXPECT(
            strHex(sig) ==
            strHex(*m.getSignature()));  // NOLINT(bugprone-unchecked-optional-access)

        auto const masterSig = sign(KeyType::Ed25519, sk, ss.slice());
        BEAST_EXPECT(strHex(masterSig) == strHex(m.getMasterSignature()));
    }

    void
    testGetKeys()
    {
        testcase("getKeys");

        ManifestCache cache;
        auto const sk = randomSecretKey();
        auto const pk = derivePublicKey(KeyType::Ed25519, sk);

        // getSigningKey should return same key if there is no manifest
        BEAST_EXPECT(cache.getSigningKey(pk) == pk);

        // getSigningKey should return the ephemeral public key
        // for the listed validator master public key
        // getMasterKey should return the listed validator master key
        // for that ephemeral public key
        auto const kp0 = randomKeyPair(KeyType::Secp256k1);
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Ed25519, kp0.second, KeyType::Secp256k1, 0),
                ManifestRateLimitCapPolicy::Uncapped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp0.first);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == pk);

        // getSigningKey should return the latest ephemeral public key
        // for the listed validator master public key
        // getMasterKey should only return a master key for the latest
        // ephemeral public key
        auto const kp1 = randomKeyPair(KeyType::Secp256k1);
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Ed25519, kp1.second, KeyType::Secp256k1, 1),
                ManifestRateLimitCapPolicy::Uncapped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp1.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);

        // getSigningKey and getMasterKey should fail if a new manifest is
        // applied with the same signing key but a higher sequence
        BEAST_EXPECT(
            ManifestDisposition::BadEphemeralKey ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Ed25519, kp1.second, KeyType::Secp256k1, 2),
                ManifestRateLimitCapPolicy::Uncapped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp1.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);

        // getSigningKey should return std::nullopt for a revoked master public
        // key getMasterKey should return std::nullopt for an ephemeral public
        // key from a revoked master public key
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeRevocation(sk, KeyType::Ed25519), ManifestRateLimitCapPolicy::Uncapped));
        BEAST_EXPECT(cache.revoked(pk));
        BEAST_EXPECT(cache.getSigningKey(pk) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == kp1.first);
    }

    void
    testValidatorToken()
    {
        testcase("validator token");

        {
            auto const valSecret = parseBase58<SecretKey>(
                TokenType::NodePrivate, "paQmjZ37pKKPMrgadBLsuf9ab7Y7EUNzh27LQrZqoexpAs31nJi");

            // Format token string to test trim()
            std::vector<std::string> const tokenBlob = {
                "    eyJ2YWxpZGF0aW9uX3NlY3JldF9rZXkiOiI5ZWQ0NWY4NjYyNDFjYzE4YTI3NDdiNT\n",
                " \tQzODdjMDYyNTkwNzk3MmY0ZTcxOTAyMzFmYWE5Mzc0NTdmYTlkYWY2IiwibWFuaWZl     \n",
                "\tc3QiOiJKQUFBQUFGeEllMUZ0d21pbXZHdEgyaUNjTUpxQzlnVkZLaWxHZncxL3ZDeE\n",
                "\t hYWExwbGMyR25NaEFrRTFhZ3FYeEJ3RHdEYklENk9NU1l1TTBGREFscEFnTms4U0tG\t  \t\n",
                "bjdNTzJmZGtjd1JRSWhBT25ndTlzQUtxWFlvdUorbDJWMFcrc0FPa1ZCK1pSUzZQU2\n",
                "hsSkFmVXNYZkFpQnNWSkdlc2FhZE9KYy9hQVpva1MxdnltR21WcmxIUEtXWDNZeXd1\n",
                "NmluOEhBU1FLUHVnQkQ2N2tNYVJGR3ZtcEFUSGxHS0pkdkRGbFdQWXk1QXFEZWRGdj\n",
                "VUSmEydzBpMjFlcTNNWXl3TFZKWm5GT3I3QzBrdzJBaVR6U0NqSXpkaXRROD0ifQ==\n",
            };

            auto const manifest =
                "JAAAAAFxIe1FtwmimvGtH2iCcMJqC9gVFKilGfw1/"
                "vCxHXXLplc2GnMhAkE1agqXxBwD"
                "wDbID6OMSYuM0FDAlpAgNk8SKFn7MO2fdkcwRQIhAOngu9sAKqXYouJ+l2V0W+"
                "sAOkVB"
                "+ZRS6PShlJAfUsXfAiBsVJGesaadOJc/"
                "aAZokS1vymGmVrlHPKWX3Yywu6in8HASQKPu"
                "gBD67kMaRFGvmpATHlGKJdvDFlWPYy5AqDedFv5TJa2w0i21eq3MYywLVJZnFO"
                "r7C0kw"
                "2AiTzSCjIzditQ8=";

            auto const token = loadValidatorToken(tokenBlob);
            BEAST_EXPECT(token);
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECT(test::equal(token->validationSecret, *valSecret));
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECT(token->manifest == manifest);
        }
        {
            std::vector<std::string> const badToken = {"bad token"};
            BEAST_EXPECT(!loadValidatorToken(badToken));
        }
    }

    void
    testManifestVersioning()
    {
        testcase("Versioning");

        auto const sk = generateSecretKey(KeyType::Ed25519, randomSeed());
        auto const pk = derivePublicKey(KeyType::Ed25519, sk);

        auto const ssk = generateSecretKey(KeyType::Secp256k1, randomSeed());
        auto const spk = derivePublicKey(KeyType::Secp256k1, ssk);

        auto const buildManifestObject = [&](std::uint16_t version) {
            STObject st(sfGeneric);
            st[sfSequence] = 3;
            st[sfPublicKey] = pk;
            st[sfSigningPubKey] = spk;

            if (version != 0)
                st[sfVersion] = version;

            sign(st, HashPrefix::Manifest, KeyType::Ed25519, sk, sfMasterSignature);
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, ssk);

            Serializer s;
            st.add(s);

            return std::string(static_cast<char const*>(s.data()), s.size());
        };

        // We understand version 0 manifests:
        BEAST_EXPECT(deserializeManifest(buildManifestObject(0)));

        // We don't understand any other versions:
        BEAST_EXPECT(!deserializeManifest(buildManifestObject(1)));
        BEAST_EXPECT(!deserializeManifest(buildManifestObject(2001)));
    }

    void
    testManifestDeserialization()
    {
        std::array<KeyType, 2> const keyTypes{{KeyType::Ed25519, KeyType::Secp256k1}};

        std::uint32_t sequence = 0;

        // public key with invalid type
        std::array<std::uint8_t, 33> const badKey{
            0x99, 0x30, 0xE7, 0xFC, 0x9D, 0x56, 0xBB, 0x25, 0xD6, 0x89, 0x3B,
            0xA3, 0xF3, 0x17, 0xAE, 0x5B, 0xCF, 0x33, 0xB3, 0x29, 0x1B, 0xD6,
            0x3D, 0xB3, 0x26, 0x54, 0xA3, 0x13, 0x22, 0x2F, 0x7F, 0xD0, 0x20,
        };

        // Short public key:
        std::array<std::uint8_t, 16> const shortKey{
            0x03,
            0x30,
            0xE7,
            0xFC,
            0x9D,
            0x56,
            0xBB,
            0x25,
            0xD6,
            0x89,
            0x3B,
            0xA3,
            0xF3,
            0x17,
            0xAE,
            0x5B,
        };

        auto const toString = [](STObject const& st) {
            Serializer s;
            st.add(s);

            return std::string(static_cast<char const*>(s.data()), s.size());
        };

        for (auto const keyType : keyTypes)
        {
            auto const sk = generateSecretKey(keyType, randomSeed());
            auto const pk = derivePublicKey(keyType, sk);

            for (auto const sKeyType : keyTypes)
            {
                auto const ssk = generateSecretKey(sKeyType, randomSeed());
                auto const spk = derivePublicKey(sKeyType, ssk);

                auto const buildManifestObject = [&](std::uint32_t seq,
                                                     std::optional<std::string> domain,
                                                     bool noSigningPublic = false,
                                                     bool noSignature = false) {
                    STObject st(sfGeneric);
                    st[sfSequence] = seq;
                    st[sfPublicKey] = pk;

                    if (domain)
                        st[sfDomain] = makeSlice(*domain);

                    if (!noSigningPublic)
                        st[sfSigningPubKey] = spk;

                    sign(st, HashPrefix::Manifest, keyType, sk, sfMasterSignature);

                    if (!noSignature)
                        sign(st, HashPrefix::Manifest, sKeyType, ssk);

                    return st;
                };

                {
                    testcase << "deserializeManifest: normal manifest (" << to_string(keyType)
                             << " + " << to_string(sKeyType) << ")";

                    {  // valid manifest without domain
                        auto const st = buildManifestObject(++sequence, std::nullopt);

                        auto const m = toString(st);
                        auto const manifest = deserializeManifest(m);

                        BEAST_EXPECT(manifest);
                        // NOLINTBEGIN(bugprone-unchecked-optional-access)
                        BEAST_EXPECT(manifest->masterKey == pk);
                        BEAST_EXPECT(manifest->signingKey == spk);
                        BEAST_EXPECT(manifest->sequence == sequence);
                        BEAST_EXPECT(*manifest->serialized == m);
                        BEAST_EXPECT(manifest->domain.empty());
                        BEAST_EXPECT(manifest->verify());
                        // NOLINTEND(bugprone-unchecked-optional-access)
                    }

                    {  // invalid manifest (empty domain)
                        auto const st = buildManifestObject(++sequence, std::string{});

                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }

                    {  // invalid manifest (domain too short)
                        auto const st = buildManifestObject(++sequence, std::string{"a.b"});
                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                    {  // invalid manifest (domain too long)
                        std::string const s(254, 'a');
                        auto const st = buildManifestObject(++sequence, s + ".example.com");
                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                    {  // invalid manifest (domain component too long)
                        std::string const s(72, 'a');
                        auto const st = buildManifestObject(++sequence, s + ".example.com");
                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }

                    auto const st = buildManifestObject(++sequence, std::string{"example.com"});

                    {
                        // valid manifest with domain
                        auto const m = toString(st);
                        auto const manifest = deserializeManifest(m);

                        BEAST_EXPECT(manifest);
                        // NOLINTBEGIN(bugprone-unchecked-optional-access)
                        BEAST_EXPECT(manifest->masterKey == pk);
                        BEAST_EXPECT(manifest->signingKey == spk);
                        BEAST_EXPECT(manifest->sequence == sequence);
                        BEAST_EXPECT(*manifest->serialized == m);
                        BEAST_EXPECT(manifest->domain == "example.com");
                        BEAST_EXPECT(manifest->verify());
                        // NOLINTEND(bugprone-unchecked-optional-access)
                    }
                    {
                        // valid manifest with invalid signature
                        auto badSigSt = st;
                        badSigSt[sfSequence] = sequence + 1;

                        auto const m = toString(badSigSt);
                        auto const manifest = deserializeManifest(m);

                        BEAST_EXPECT(manifest);
                        // NOLINTBEGIN(bugprone-unchecked-optional-access)
                        BEAST_EXPECT(manifest->masterKey == pk);
                        BEAST_EXPECT(manifest->signingKey == spk);
                        BEAST_EXPECT(manifest->sequence == sequence + 1);
                        BEAST_EXPECT(*manifest->serialized == m);
                        BEAST_EXPECT(manifest->domain == "example.com");
                        BEAST_EXPECT(!manifest->verify());
                        // NOLINTEND(bugprone-unchecked-optional-access)
                    }
                    {
                        // reject missing sequence
                        auto badSt = st;
                        BEAST_EXPECT(badSt.delField(sfSequence));
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject missing public key
                        auto badSt = st;
                        BEAST_EXPECT(badSt.delField(sfPublicKey));
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject invalid public key type
                        auto badSt = st;
                        badSt[sfPublicKey] = makeSlice(badKey);
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject short public key
                        auto badSt = st;
                        badSt[sfPublicKey] = makeSlice(shortKey);
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject missing signing public key
                        auto badSt = st;
                        BEAST_EXPECT(badSt.delField(sfSigningPubKey));
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject invalid signing public key type
                        auto badSt = st;
                        badSt[sfSigningPubKey] = makeSlice(badKey);
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject short signing public key
                        auto badSt = st;
                        badSt[sfSigningPubKey] = makeSlice(shortKey);
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject missing signature
                        auto badSt = st;
                        BEAST_EXPECT(badSt.delField(sfMasterSignature));
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject missing signing key signature
                        auto badSt = st;
                        BEAST_EXPECT(badSt.delField(sfSignature));
                        BEAST_EXPECT(!deserializeManifest(toString(badSt)));
                    }
                    {
                        // reject matching master & ephemeral keys
                        STObject st(sfGeneric);
                        st[sfSequence] = 314159;
                        st[sfPublicKey] = pk;
                        st[sfSigningPubKey] = pk;

                        sign(st, HashPrefix::Manifest, keyType, sk, sfMasterSignature);

                        sign(st, HashPrefix::Manifest, sKeyType, sk);

                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                }

                {
                    testcase << "deserializeManifest: revocation manifest (" << to_string(keyType)
                             << " + " << to_string(sKeyType) << ")";

                    // valid revocation
                    {
                        auto const st = buildManifestObject(
                            std::numeric_limits<std::uint32_t>::max(), std::nullopt, true, true);

                        auto const m = toString(st);
                        auto const manifest = deserializeManifest(m);

                        BEAST_EXPECT(manifest);
                        // NOLINTBEGIN(bugprone-unchecked-optional-access)
                        BEAST_EXPECT(manifest->masterKey == pk);

                        // Since this manifest is revoked, it should not have a signingKey
                        BEAST_EXPECT(!manifest->signingKey);
                        BEAST_EXPECT(manifest->revoked());
                        BEAST_EXPECT(manifest->domain.empty());
                        BEAST_EXPECT(*manifest->serialized == m);
                        BEAST_EXPECT(manifest->verify());
                        // NOLINTEND(bugprone-unchecked-optional-access)
                    }

                    {  // can't specify an ephemeral signing key
                        auto const st = buildManifestObject(
                            std::numeric_limits<std::uint32_t>::max(), std::nullopt, true, false);

                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                    {  // can't specify an ephemeral signature
                        auto const st = buildManifestObject(
                            std::numeric_limits<std::uint32_t>::max(), std::nullopt, false, true);

                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                    {  // can't specify an ephemeral key & signature
                        auto const st = buildManifestObject(
                            std::numeric_limits<std::uint32_t>::max(), std::nullopt, false, false);

                        BEAST_EXPECT(!deserializeManifest(toString(st)));
                    }
                }
            }
        }
    }

    void
    testUovKeyForms()
    {
        testcase("deserializeManifest: uov key forms");
        beast::Journal const journal(beast::Journal::getNullSink());

        // The manifest object of serialized bytes, to change one field of it.
        auto const parsed = [](std::string const& manifest) {
            SerialIter sit(manifest.data(), manifest.size());
            return STObject(sit, sfGeneric);
        };

        // A secp256k1 master with a uov signing key, as a validator's.
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const& signing = jtx::uovVectorKey(0);
        auto const validator = jtx::uovValidatorManifest(master, signing, 1);

        // At most the 46,979 bytes of a manifest with one uov key, less the 130 bytes of its
        // largest domain field: the master signature is 72 bytes or fewer. Above the 358 bytes
        // of a manifest in a list.
        BEAST_EXPECTS(validator.size() <= 46'849, std::to_string(validator.size()));
        BEAST_EXPECT(!deserializeManifest(
            makeSlice(validator), EnabledAlgorithms::alwaysEnabled(), journal));
        {
            auto const m = deserializeManifest(validator);
            BEAST_EXPECT(m && m->verify());
            BEAST_EXPECT(m);
            if (!m)
                return;
            BEAST_EXPECTS(m->masterKey == master.first, strHex(m->masterKey));
            BEAST_EXPECT(!m->masterKeyForm);
            BEAST_EXPECTS(
                m && m->signingKey &&
                    strHex(*m->signingKey) ==
                        "F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7",
                m && m->signingKey ? strHex(*m->signingKey) : "no signing key");
            if (!BEAST_EXPECT(m->signingKeyForm))
                return;
            BEAST_EXPECTS(
                m->signingKeyForm->size() == signing.keyForm.size(),
                std::to_string(m->signingKeyForm->size()));
            BEAST_EXPECT(*m->signingKeyForm == makeSlice(signing.keyForm));
        }

        // A changed uov signature does not verify.
        {
            STObject tampered = parsed(validator);
            auto sig = tampered.getFieldVL(sfSignature);
            sig.front() ^= 0x01;
            tampered[sfSignature] = makeSlice(sig);
            auto const m = deserializeManifest(jtx::serialized(tampered), journal);
            BEAST_EXPECT(m && !m->verify());
        }

        // A uov master with a uov signing key, as a publisher's: the 93,474 bytes of a manifest
        // with two uov keys, and 2 + 11 bytes for the domain field.
        auto const& uovMaster = jtx::uovVectorKey(1);
        auto const publisher = jtx::uovMasterManifest(uovMaster, signing, 1, "example.com");
        BEAST_EXPECTS(publisher.size() == 93'487, std::to_string(publisher.size()));
        BEAST_EXPECT(deserializeManifest(publisher));
        BEAST_EXPECT(!deserializeManifest(
            makeSlice(publisher), EnabledAlgorithms::alwaysEnabled(), journal));
        {
            auto const m = deserializeManifest(publisher, journal);
            BEAST_EXPECT(m && m->verify());
            BEAST_EXPECTS(
                m &&
                    strHex(m->masterKey) ==
                        "F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4",
                m ? strHex(m->masterKey) : "no manifest");
            BEAST_EXPECT(m);
            if (!m)
                return;
            if (!BEAST_EXPECT(m->masterKeyForm))
                return;
            BEAST_EXPECTS(
                m->masterKeyForm->size() == uovMaster.keyForm.size(),
                std::to_string(m->masterKeyForm->size()));
            BEAST_EXPECT(*m->masterKeyForm == makeSlice(uovMaster.keyForm));
            BEAST_EXPECT(m && publicKeyType(m->masterKey) == KeyType::UOV);
        }

        // The master signature is checked with the master's key form.
        {
            STObject wrongMaster = parsed(publisher);
            wrongMaster[sfMasterSignature] =
                makeSlice(jtx::uovSign(signing, jtx::manifestSigningData(wrongMaster).slice()));
            auto const m = deserializeManifest(jtx::serialized(wrongMaster), journal);
            BEAST_EXPECT(m && !m->verify());
        }

        // A uov master revokes itself.
        {
            auto const m = deserializeManifest(jtx::uovMasterRevocation(uovMaster), journal);
            BEAST_EXPECT(m && m->revoked() && m->verify());
        }
    }

    void
    testBytesOutsideTheFields()
    {
        testcase("deserializeManifest: bytes after the fields, and a key form outside its field");

        auto const& signing = jtx::uovVectorKey(0);
        auto const& uovMaster = jtx::uovVectorKey(1);
        auto const& forger = jtx::uovVectorKey(2);
        auto const revocation = std::numeric_limits<std::uint32_t>::max();

        auto const after = '\xE1' + std::string(4, '\0');

        // A manifest is refused when an end-of-object marker follows its fields, with or without
        // bytes after the marker.
        for (auto const& manifest :
             {tokenManifest(), jtx::uovMasterManifest(uovMaster, signing, 1)})
        {
            BEAST_EXPECT(deserializeManifest(manifest));
            BEAST_EXPECT(!deserializeManifest(manifest + '\xE1'));
            BEAST_EXPECT(!deserializeManifest(manifest + after));
        }
        BEAST_EXPECT(!deserializeManifest(
            jtx::uovValidatorManifest(randomKeyPair(KeyType::Ed25519), signing, 1) + after));

        // No key form is taken from the bytes after the marker. The revocation of a uov master
        // key that another uov key signed, with the key form of that key after the marker.
        BEAST_EXPECT(!deserializeManifest(
            jtx::manifestWithKeyFormAfterObject(makeSlice(uovMaster.keyForm), forger, revocation)));

        // The same for a classical master key, as a revocation and with a signing key.
        auto const master = randomKeyPair(KeyType::Ed25519);
        BEAST_EXPECT(!deserializeManifest(
            jtx::manifestWithKeyFormAfterObject(master.first.slice(), forger, revocation)));
        BEAST_EXPECT(!deserializeManifest(
            jtx::manifestWithKeyFormAfterObject(
                master.first.slice(), forger, 2, randomKeyPair(KeyType::Secp256k1))));
    }

    void
    testLoadWithBytesAfterObject()
    {
        testcase("load: a stored classical manifest with bytes after its fields");

        jtx::Env env(*this);
        DatabaseCon::Setup setup;
        setup.dataDir = getDatabasePath();
        std::string const dbName("ManifestBytesAfterTestDB");
        {
            auto dbCon = makeTestWalletDB(setup, dbName, env.journal);
            auto const master = randomKeyPair(KeyType::Ed25519);
            auto const signing = randomKeyPair(KeyType::Secp256k1);
            auto const stored =
                base64Decode(makeManifestString(
                    master.first, master.second, signing.first, signing.second, 3)) +
                '\xE1' + std::string(4, '\0');
            {
                auto db = dbCon->checkoutDb();
                addValidatorManifest(*db, stored);
            }

            // The cache does not load it.
            ManifestCache loaded;
            loaded.load(*dbCon, "ValidatorManifests");
            BEAST_EXPECT(!loaded.getManifest(master.first));
            BEAST_EXPECT(loaded.getSigningKey(master.first) == master.first);
        }
        std::filesystem::remove(getDatabasePath() / std::filesystem::path(dbName));
    }

    void
    testUovValidatorKeysEnabled()
    {
        testcase("validatorKeysEnabled: uov signing key");
        // The two rules differ by QuantumUOV only.
        auto const uovSet = amendmentSet(jtx::testableAmendments());
        auto const offSet = amendmentSet(jtx::testableAmendments() - featureQuantumUOV);
        Rules const uov{uovSet};
        Rules const off{offSet};

        auto const& signing = jtx::uovKey(0);
        auto const keysEnabled = [&signing](KeyType masterType, Rules const& rules) {
            auto const m = deserializeManifest(
                jtx::uovValidatorManifest(randomKeyPair(masterType), signing, 1));
            return m && validatorKeysEnabled(*m, rules);
        };

        // A secp256k1 or Ed25519 master with a uov signing key needs QuantumUOV.
        for (auto const masterType : {KeyType::Secp256k1, KeyType::Ed25519})
        {
            BEAST_EXPECT(keysEnabled(masterType, uov));
            BEAST_EXPECT(!keysEnabled(masterType, off));
        }

        // A uov master, named by its reference, needs QuantumUOV and a uov signing key: a
        // classical signing key under it gains nothing from it. A revocation needs QuantumUOV.
        {
            auto const& master = jtx::uovKey(1);
            auto const uovSigned = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECT(uovSigned);
            if (!uovSigned)
                return;
            BEAST_EXPECTS(uovSigned->masterKey == master.reference, strHex(uovSigned->masterKey));
            BEAST_EXPECT(uovSigned && validatorKeysEnabled(*uovSigned, uov));
            BEAST_EXPECT(uovSigned && !validatorKeysEnabled(*uovSigned, off));

            for (auto const signingType : {KeyType::Secp256k1, KeyType::Ed25519})
            {
                auto const m = deserializeManifest(
                    jtx::uovMasterManifest(master, randomKeyPair(signingType), 1));
                BEAST_EXPECT(m && m->masterKeyForm && m->verify());
                BEAST_EXPECT(m && !validatorKeysEnabled(*m, uov));
            }

            auto const revoked = deserializeManifest(jtx::uovMasterRevocation(master));
            BEAST_EXPECT(revoked && revoked->revoked() && revoked->verify());
            BEAST_EXPECT(revoked && validatorKeysEnabled(*revoked, uov));
            BEAST_EXPECT(revoked && !validatorKeysEnabled(*revoked, off));
        }

        // Classical keys need neither amendment.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            auto const m = deserializeManifest(base64Decode(
                makeManifestString(master.first, master.second, secp.first, secp.second, 1)));
            BEAST_EXPECT(m && validatorKeysEnabled(*m, off));
        }

        // A signing key that is a reference with no key form, which no parse gives: the
        // manifest carries no key that verifies for it.
        {
            Manifest const m(
                std::make_shared<std::string const>(),
                randomKeyPair(KeyType::Secp256k1).first,
                signing.reference,
                1,
                "",
                {},
                {});
            BEAST_EXPECT(!validatorKeysEnabled(m, true));

            // Two manifests that differ in one field are not equal.
            auto const other = randomKeyPair(KeyType::Secp256k1).first;
            Manifest const sequence(m.serialized, m.masterKey, m.signingKey, 2, "", {}, {});
            BEAST_EXPECT(!(m == sequence));
            Manifest const masterKey(m.serialized, other, m.signingKey, 1, "", {}, {});
            BEAST_EXPECT(!(m == masterKey));
            Manifest const signingKey(m.serialized, m.masterKey, other, 1, "", {}, {});
            BEAST_EXPECT(!(m == signingKey));
            Manifest const domain(
                m.serialized, m.masterKey, m.signingKey, 1, "example.com", {}, {});
            BEAST_EXPECT(!(m == domain));
        }

        // A key field holds a secp256k1 key, an Ed25519 key or a uov key
        // form. A manifest whose key field holds a uov reference, of 33 bytes
        // or of 21 bytes, does not parse.
        {
            auto const validatorReference =
                strUnHex("F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7");
            auto const accountReference = strUnHex("F16CC356BC0F87F99450C66C29043BC4EC314B4CDD");
            BEAST_EXPECT(validatorReference && accountReference);
            if (!validatorReference || !accountReference)
                return;
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            // No key signs for a reference: its signature field holds 64 zero bytes.
            Blob const noSignature(64);

            auto const asMaster = [&](Blob const& reference) {
                STObject st(sfGeneric);
                st[sfSequence] = 1;
                st[sfPublicKey] = makeSlice(reference);
                st[sfSigningPubKey] = secp.first;
                sign(st, HashPrefix::Manifest, KeyType::Secp256k1, secp.second);
                st[sfMasterSignature] = makeSlice(noSignature);
                return st;
            };
            auto const asSigning = [&](Blob const& reference) {
                STObject st(sfGeneric);
                st[sfSequence] = 1;
                st[sfPublicKey] = secp.first;
                st[sfSigningPubKey] = makeSlice(reference);
                st[sfSignature] = makeSlice(noSignature);
                sign(st, HashPrefix::Manifest, KeyType::Secp256k1, secp.second, sfMasterSignature);
                return st;
            };

            BEAST_EXPECTS(
                !deserializeManifest(asMaster(*validatorReference)),
                "33 byte reference as master key");
            BEAST_EXPECTS(
                !deserializeManifest(asSigning(*validatorReference)),
                "33 byte reference as signing key");
            BEAST_EXPECTS(
                !deserializeManifest(asMaster(*accountReference)),
                "21 byte reference as master key");
            BEAST_EXPECTS(
                !deserializeManifest(asSigning(*accountReference)),
                "21 byte reference as signing key");
        }

        // A uov master key over a uov signing key is accepted only where uov keys are.
        {
            auto const seed1 =
                strUnHex("FFFEFDFCFBFAF9F8F7F6F5F4F3F2F1F0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1E0");
            BEAST_EXPECT(seed1);
            if (!seed1)
                return;
            auto const master = jtx::uovValidatorKey(SecretKey{makeSlice(*seed1)});
            auto const m = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECT(m);
            if (!m)
                return;
            BEAST_EXPECT(validatorKeysEnabled(*m, true));
            BEAST_EXPECT(!validatorKeysEnabled(*m, false));
        }
    }

    void
    testUovManifestBound()
    {
        testcase("Manifest bound: uov keys with QuantumUOV");
        // The two rules differ by QuantumUOV only.
        auto const uovSet = amendmentSet(jtx::testableAmendments());
        auto const offSet = amendmentSet(jtx::testableAmendments() - featureQuantumUOV);
        Rules const uov{uovSet};
        Rules const off{offSet};

        BEAST_EXPECTS(maxManifestBytes(uov) == 96'000, std::to_string(maxManifestBytes(uov)));
        BEAST_EXPECTS(maxManifestBytes(off) == 358, std::to_string(maxManifestBytes(off)));

        // A uov master and a uov signing key with a 128 byte domain: the largest manifest. It
        // has no sfVersion: only version 0 is read, and a default field is not serialized.
        auto const& master = jtx::uovKey(0);
        auto const& signing = jtx::uovKey(1);
        std::string const domain = std::string(63, 'a') + "." + std::string(60, 'b') + ".com";
        BEAST_EXPECTS(domain.size() == 128, std::to_string(domain.size()));
        auto const s = jtx::uovMasterManifest(master, signing, 1, domain);
        BEAST_EXPECTS(s.size() == 93'604, std::to_string(s.size()));

        BEAST_EXPECT(
            deserializeManifest(makeSlice(s), uov, beast::Journal{beast::Journal::getNullSink()}));
        BEAST_EXPECT(
            !deserializeManifest(makeSlice(s), off, beast::Journal{beast::Journal::getNullSink()}));
    }

    void
    testUovSigningKeyForm()
    {
        testcase("ManifestCache: uov key form of a validator reference");
        ManifestCache cache;
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const& first = jtx::uovKey(0);
        auto const& second = jtx::uovKey(1);

        auto const apply = [&cache](std::string const& serialized) {
            auto m = deserializeManifest(serialized);
            if (!m)
                return ManifestDisposition::Invalid;
            return cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        };

        BEAST_EXPECT(!cache.getSigningKeyForm(first.reference));

        // The log text names the reference in hex, its only text form.
        {
            auto const m = deserializeManifest(jtx::uovValidatorManifest(master, first, 1));
            BEAST_EXPECT(m);
            if (!m)
                return;
            auto const text = to_string(*m);
            BEAST_EXPECTS(text.contains(strHex(first.reference)), text);
            BEAST_EXPECTS(
                !text.contains(encodeBase58Token(
                    TokenType::NodePublic, first.reference.data(), first.reference.size())),
                text);
        }

        auto const firstDisposition = apply(jtx::uovValidatorManifest(master, first, 1));
        BEAST_EXPECTS(
            firstDisposition == ManifestDisposition::Accepted, to_string(firstDisposition));
        {
            auto const form = cache.getSigningKeyForm(first.reference);
            if (!BEAST_EXPECT(form))
                return;
            BEAST_EXPECTS(form->size() == first.keyForm.size(), std::to_string(form->size()));
            BEAST_EXPECT(*form == makeSlice(first.keyForm));
            // The cache shares the key form it holds; it makes no copy per caller.
            BEAST_EXPECT(form && form == cache.getSigningKeyForm(first.reference));
            BEAST_EXPECTS(
                cache.getMasterKey(first.reference) == master.first,
                strHex(cache.getMasterKey(first.reference)));
            BEAST_EXPECT(cache.getSigningKey(master.first) == first.reference);
        }

        // A rotated key no longer resolves; the new one does.
        auto const secondDisposition = apply(jtx::uovValidatorManifest(master, second, 2));
        BEAST_EXPECTS(
            secondDisposition == ManifestDisposition::Accepted, to_string(secondDisposition));
        BEAST_EXPECT(!cache.getSigningKeyForm(first.reference));
        {
            auto const form = cache.getSigningKeyForm(second.reference);
            if (!BEAST_EXPECT(form))
                return;
            BEAST_EXPECTS(form->size() == second.keyForm.size(), std::to_string(form->size()));
            BEAST_EXPECT(*form == makeSlice(second.keyForm));
        }

        // A revoked master key's last signing key no longer resolves.
        auto const revokedDisposition =
            apply(base64Decode(makeRevocationString(master.second, KeyType::Secp256k1)));
        BEAST_EXPECTS(
            revokedDisposition == ManifestDisposition::Accepted, to_string(revokedDisposition));
        BEAST_EXPECT(!cache.getSigningKeyForm(second.reference));

        // A key that is not uov has no key form.
        auto const classicalMaster = randomKeyPair(KeyType::Secp256k1);
        auto const classical = randomKeyPair(KeyType::Secp256k1);
        auto const classicalDisposition = apply(base64Decode(makeManifestString(
            classicalMaster.first, classicalMaster.second, classical.first, classical.second, 1)));
        BEAST_EXPECTS(
            classicalDisposition == ManifestDisposition::Accepted, to_string(classicalDisposition));
        BEAST_EXPECT(!cache.getSigningKeyForm(classical.first));
    }

    void
    testUnlistedUovKeyCache()
    {
        testcase("ManifestCache: uov key of an unlisted validator");
        ManifestCache cache;
        auto const apply = [&cache](std::string const& serialized) {
            auto m = deserializeManifest(serialized);
            if (!m)
                return ManifestDisposition::Invalid;
            return cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Capped);
        };

        // The cache holds the verified manifest of an unlisted validator in probation, and a
        // held manifest keeps the expansion of its signing key: true.
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = jtx::randomUOVValidatorKey();
        BEAST_EXPECTS(
            !uov::detail::isExpansionCached(makeSlice(signing.keyForm)), strHex(signing.seed));
        auto const heldDisposition = apply(jtx::uovValidatorManifest(master, signing, 1));
        BEAST_EXPECTS(
            heldDisposition == ManifestDisposition::AcceptedProbation, to_string(heldDisposition));
        BEAST_EXPECTS(
            uov::detail::isExpansionCached(makeSlice(signing.keyForm)), strHex(signing.seed));

        // A manifest whose uov signature does not verify caches nothing.
        auto const other = jtx::randomUOVValidatorKey();
        jtx::UOVValidatorKey const forged{
            .seed = signing.seed,
            .keyForm = other.keyForm,
            .reference = other.reference,
            .keyID = other.keyID,
            .secret = signing.secret,
        };
        auto const forgedDisposition =
            apply(jtx::uovValidatorManifest(randomKeyPair(KeyType::Secp256k1), forged, 1));
        BEAST_EXPECTS(
            forgedDisposition == ManifestDisposition::Invalid, to_string(forgedDisposition));
        BEAST_EXPECTS(
            !uov::detail::isExpansionCached(makeSlice(other.keyForm)), strHex(other.seed));
    }

    void
    testUntrustedUovUpdateRate()
    {
        testcase("Manifest: an untrusted master key updates its uov manifest once in 10 minutes");
        using namespace std::chrono_literals;
        TestStopwatch clock;
        ManifestCache cache{
            beast::Journal{beast::Journal::getNullSink()}, kMaxUntrustedCount, clock};
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const apply = [&](jtx::UOVValidatorKey const& signing, std::uint32_t sequence) {
            auto m = deserializeManifest(jtx::uovValidatorManifest(master, signing, sequence));
            if (!BEAST_EXPECT(m))
                return ManifestDisposition::Invalid;
            return cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Capped);
        };

        {
            auto const disposition = apply(jtx::uovKey(0), 1);
            BEAST_EXPECTS(
                disposition == ManifestDisposition::AcceptedProbation, to_string(disposition));
        }
        // A new uov signing key at the same time: refused, and the first key stays.
        {
            auto const disposition = apply(jtx::uovKey(1), 2);
            BEAST_EXPECTS(
                disposition == ManifestDisposition::UntrustedRate, to_string(disposition));
            BEAST_EXPECT(cache.getSigningKey(master.first) == jtx::uovKey(0).reference);
        }
        clock.advance(10min);
        {
            auto const disposition = apply(jtx::uovKey(2), 3);
            BEAST_EXPECTS(
                disposition == ManifestDisposition::AcceptedProbation, to_string(disposition));
            BEAST_EXPECT(cache.getSigningKey(master.first) == jtx::uovKey(2).reference);
        }

        // The first uov manifest of a master key that the cache holds with a secp256k1
        // signing key follows no uov manifest: the cache stores it at the same time, as an
        // update inside kUntrustedUpdateMinInterval.
        {
            auto const other = randomKeyPair(KeyType::Secp256k1);
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            auto classical = deserializeManifest(base64Decode(
                makeManifestString(other.first, other.second, secp.first, secp.second, 1)));
            auto uov = deserializeManifest(jtx::uovValidatorManifest(other, jtx::uovKey(1), 2));
            if (!BEAST_EXPECT(classical && uov))
                return;
            auto const classicalDisposition =
                cache.applyManifest(std::move(*classical), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(
                classicalDisposition == ManifestDisposition::AcceptedProbation,
                to_string(classicalDisposition));
            auto const uovDisposition =
                cache.applyManifest(std::move(*uov), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(
                uovDisposition == ManifestDisposition::UntrustedThrottled,
                to_string(uovDisposition));
            BEAST_EXPECT(cache.getSigningKey(other.first) == jtx::uovKey(1).reference);
        }
    }

    void
    testUovUpdateRateAfterUncapped()
    {
        testcase(
            "Manifest: the uov update rate holds for a master key that the cache first held "
            "uncapped");
        TestStopwatch clock;
        ManifestCache cache{
            beast::Journal{beast::Journal::getNullSink()}, kMaxUntrustedCount, clock};
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const apply = [&](jtx::UOVValidatorKey const& signing,
                               std::uint32_t sequence,
                               ManifestRateLimitCapPolicy policy) {
            auto m = deserializeManifest(jtx::uovValidatorManifest(master, signing, sequence));
            if (!BEAST_EXPECT(m))
                return ManifestDisposition::Invalid;
            return cache.applyManifest(std::move(*m), policy);
        };
        auto const capped = ManifestRateLimitCapPolicy::Capped;
        auto const uncapped = ManifestRateLimitCapPolicy::Uncapped;

        // Each signing key is new, so the process holds no expansion of it.
        auto const first = jtx::randomUOVValidatorKey();
        auto const second = jtx::randomUOVValidatorKey();
        auto const third = jtx::randomUOVValidatorKey();
        auto const fourth = jtx::randomUOVValidatorKey();
        auto const fifth = jtx::randomUOVValidatorKey();

        // The key is trusted at first, so it is in no untrusted tier.
        {
            auto const disposition = apply(first, 1, uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        }
        // The first capped update is stored, at the cost of one key expansion.
        {
            auto const before = uov::detail::expansionCount();
            auto const disposition = apply(second, 2, capped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            auto const expansions = uov::detail::expansionCount() - before;
            BEAST_EXPECTS(expansions == 1, std::to_string(expansions));
        }
        // A second capped update at the same time: refused with no key expansion.
        {
            auto const before = uov::detail::expansionCount();
            auto const disposition = apply(third, 3, capped);
            BEAST_EXPECTS(
                disposition == ManifestDisposition::UntrustedRate, to_string(disposition));
            auto const expansions = uov::detail::expansionCount() - before;
            BEAST_EXPECTS(expansions == 0, std::to_string(expansions));
            BEAST_EXPECT(cache.getSigningKey(master.first) == second.reference);
        }
        // An uncapped update at the same time is not refused, and the capped update after
        // it is the first one again.
        {
            auto const disposition = apply(third, 3, uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        }
        {
            auto const disposition = apply(fourth, 4, capped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            BEAST_EXPECT(cache.getSigningKey(master.first) == fourth.reference);
        }
        // The same holds after the key becomes listed.
        cache.promoteToTrusted(master.first);
        {
            auto const disposition = apply(fifth, 5, capped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            BEAST_EXPECT(cache.getSigningKey(master.first) == fifth.reference);
        }
    }

    void
    testUovManifestLogKey()
    {
        testcase("Manifest: the log lines name a uov master key in hex");
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache cache{beast::Journal{sink}};
        auto const manifest = jtx::uovMasterManifest(jtx::uovVectorKey(1), jtx::uovVectorKey(0), 1);
        for (auto const expected : {ManifestDisposition::Accepted, ManifestDisposition::Stale})
        {
            auto m = deserializeManifest(manifest);
            if (!BEAST_EXPECT(m))
                return;
            auto const disposition =
                cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == expected, to_string(disposition));
        }
        // The validator reference of the second vector of UOVVectors.h.
        BEAST_EXPECT(
            sink.messages().str().find(
                "F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4") !=
            std::string::npos);
    }

    void
    testManifestDomainNames()
    {
        testcase("Manifest Domain Names");

        auto const sk1 = generateSecretKey(KeyType::Secp256k1, randomSeed());
        auto const pk1 = derivePublicKey(KeyType::Secp256k1, sk1);

        auto const sk2 = generateSecretKey(KeyType::Secp256k1, randomSeed());
        auto const pk2 = derivePublicKey(KeyType::Secp256k1, sk2);

        auto const test = [&](std::string domain) {
            STObject st(sfGeneric);
            st[sfSequence] = 7;
            st[sfPublicKey] = pk1;
            st[sfDomain] = makeSlice(domain);
            st[sfSigningPubKey] = pk2;

            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, sk1, sfMasterSignature);
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, sk2);

            Serializer s;
            st.add(s);

            return deserializeManifest(std::string(static_cast<char const*>(s.data()), s.size()));
        };

        BEAST_EXPECT(test("example.com"));
        BEAST_EXPECT(test("test.example.com"));
        BEAST_EXPECT(test("example-domain.com"));
        BEAST_EXPECT(test("xn--mxavchb.gr"));
        BEAST_EXPECT(test("test.xn--mxavchb.gr"));
        BEAST_EXPECT(test("123.gr"));
        BEAST_EXPECT(test("x.yz"));
        BEAST_EXPECT(test(std::string(63, 'a') + ".example.com"));
        BEAST_EXPECT(test(std::string(63, 'a') + "." + std::string(63, 'b')));

        // No period
        BEAST_EXPECT(!test("example"));

        // Leading period:
        BEAST_EXPECT(!test(".com"));
        BEAST_EXPECT(!test(".example.com"));

        // A trailing period is technically valid but we don't allow it
        BEAST_EXPECT(!test("example.com."));

        // A component can't start or end with a dash
        BEAST_EXPECT(!test("-example.com"));
        BEAST_EXPECT(!test("example-.com"));

        // Empty component:
        BEAST_EXPECT(!test("double..periods.example.com"));

        // TLD too short or too long:
        BEAST_EXPECT(!test("example.x"));
        BEAST_EXPECT(!test("example." + std::string(64, 'a')));

        // Invalid characters:
        BEAST_EXPECT(!test("example.com-org"));
        BEAST_EXPECT(!test("bang!.com"));
        BEAST_EXPECT(!test("bang!.example.com"));

        // Too short
        BEAST_EXPECT(!test("a.b"));

        // Single component too long:
        BEAST_EXPECT(!test(std::string(64, 'a') + ".com"));
        BEAST_EXPECT(!test(std::string(64, 'a') + ".example.com"));

        // Multiple components too long:
        BEAST_EXPECT(!test(std::string(64, 'a') + "." + std::string(64, 'b')));
        BEAST_EXPECT(!test(std::string(64, 'a') + "." + std::string(64, 'b')));

        // Overall too long:
        BEAST_EXPECT(!test(std::string(63, 'a') + "." + std::string(63, 'b') + ".example.com"));
    }

    void
    testManifestCacheLogs()
    {
        testcase("ManifestCache: each disposition with a log sink");
        using D = ManifestDisposition;
        auto const capped = ManifestRateLimitCapPolicy::Capped;

        // The cache writes a log line for each disposition. The sink takes
        // every severity, so each of those lines is written.
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache cache{beast::Journal{sink}};

        auto const skA = randomSecretKey();
        auto const pkA = derivePublicKey(KeyType::Ed25519, skA);
        auto const kpA0 = randomKeyPair(KeyType::Secp256k1);
        auto const kpA1 = randomKeyPair(KeyType::Secp256k1);
        auto const a0 = makeManifest(skA, KeyType::Ed25519, kpA0.second, KeyType::Secp256k1, 0);
        auto const a1 = makeManifest(skA, KeyType::Ed25519, kpA1.second, KeyType::Secp256k1, 1);

        // A new master key, the same manifest again, and a new signing key
        // inside kUntrustedUpdateMinInterval.
        expectApply(cache, a0, capped, D::AcceptedProbation);
        expectApply(cache, a0, capped, D::Stale);
        expectApply(cache, a1, capped, D::UntrustedThrottled);

        // A master signature that does not verify.
        expectApply(
            cache,
            makeManifest(
                randomSecretKey(),
                KeyType::Ed25519,
                randomSecretKey(),
                KeyType::Secp256k1,
                1,
                true),  // invalidSig
            capped,
            D::Invalid);

        // A master key that is the current signing key of another master key.
        expectApply(
            cache,
            makeManifest(kpA1.second, KeyType::Secp256k1, randomSecretKey(), KeyType::Ed25519, 47),
            capped,
            D::BadMasterKey);

        // A revocation.
        expectApply(cache, makeRevocation(skA, KeyType::Ed25519), capped, D::AcceptedProbation);
        BEAST_EXPECT(cache.revoked(pkA));

        // A signing key that is the master key of a cached manifest.
        auto const skE = randomSecretKey();
        expectApply(
            cache,
            makeManifest(skE, KeyType::Ed25519, randomSecretKey(), KeyType::Secp256k1, 1),
            capped,
            D::AcceptedProbation);
        expectApply(
            cache,
            makeManifest(randomSecretKey(), KeyType::Ed25519, skE, KeyType::Ed25519, 1),
            capped,
            D::BadEphemeralKey);
    }

    void
    testRevokedManifestNotGiven()
    {
        testcase("ManifestCache: no manifest is given for a revoked master key");
        using D = ManifestDisposition;
        auto const capped = ManifestRateLimitCapPolicy::Capped;

        ManifestCache cache;
        auto const sk = randomSecretKey();
        auto const pk = derivePublicKey(KeyType::Ed25519, sk);
        auto const first =
            makeManifest(sk, KeyType::Ed25519, randomSecretKey(), KeyType::Secp256k1, 1);

        expectApply(cache, first, capped, D::AcceptedProbation);
        BEAST_EXPECT(cache.getManifest(pk) == *first.serialized);

        expectApply(cache, makeRevocation(sk, KeyType::Ed25519), capped, D::AcceptedProbation);
        BEAST_EXPECT(cache.revoked(pk));
        BEAST_EXPECT(cache.getManifest(pk) == std::nullopt);
    }

    void
    testManifestEquality()
    {
        testcase("Manifest: equality");

        auto const master = randomKeyPair(KeyType::Secp256k1).first;
        auto const signing = randomKeyPair(KeyType::Secp256k1).first;
        auto const bytes = std::make_shared<std::string const>("manifest");
        Manifest const m(bytes, master, signing, 1, "example.com");

        // The same fields and the same bytes in another string.
        Manifest const same(
            std::make_shared<std::string const>("manifest"), master, signing, 1, "example.com");
        BEAST_EXPECT(m == same);

        // Other bytes, with every field the same.
        Manifest const otherBytes(
            std::make_shared<std::string const>("MANIFEST"), master, signing, 1, "example.com");
        BEAST_EXPECT(!(m == otherBytes));

        // A domain of the same length.
        Manifest const otherDomain(bytes, master, signing, 1, "example.org");
        BEAST_EXPECT(!(m == otherDomain));

        // No signing key on one side.
        Manifest const noSigningKey(bytes, master, std::nullopt, 1, "example.com");
        BEAST_EXPECT(!(m == noSigningKey));
        BEAST_EXPECT(!(noSigningKey == m));
    }

    void
    testManifestEdges()
    {
        testcase("Manifest: verify and deserialize edges");

        // A manifest that is not a revocation and has no signing key does
        // not verify.
        {
            auto const parsed = deserializeManifest(tokenManifest());
            BEAST_EXPECT(parsed);
            if (!parsed)
                return;
            BEAST_EXPECT(parsed->verify());
            Manifest const m(
                std::make_shared<std::string const>(tokenManifest()),
                parsed->masterKey,
                std::nullopt,
                1,
                "");
            BEAST_EXPECT(!m.verify());
        }

        // A uov signing key with no sfSignature does not verify.
        {
            auto const seed0 =
                strUnHex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
            BEAST_EXPECT(seed0);
            if (!seed0)
                return;
            auto const signing = jtx::uovValidatorKey(SecretKey{makeSlice(*seed0)});
            auto const master = randomKeyPair(KeyType::Secp256k1);

            STObject st(sfGeneric);
            st[sfSequence] = 1;
            st[sfPublicKey] = master.first;
            st[sfSigningPubKey] = makeSlice(signing.keyForm);
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, master.second, sfMasterSignature);
            Serializer s;
            st.add(s);

            Manifest const m(
                std::make_shared<std::string const>(static_cast<char const*>(s.data()), s.size()),
                master.first,
                signing.reference,
                1,
                "",
                {},
                jtx::sharedKeyForm(signing.keyForm));
            BEAST_EXPECT(!m.verify());
        }

        // No bytes are no manifest.
        BEAST_EXPECT(!deserializeManifest(std::string{}));

        // A manifest of version 1 is not read.
        {
            auto const master = randomKeyPair(KeyType::Ed25519);
            auto const signing = randomKeyPair(KeyType::Secp256k1);
            STObject st(sfGeneric);
            st[sfVersion] = std::uint16_t{1};
            st[sfSequence] = 1;
            st[sfPublicKey] = master.first;
            st[sfSigningPubKey] = signing.first;
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, signing.second);
            sign(st, HashPrefix::Manifest, KeyType::Ed25519, master.second, sfMasterSignature);
            BEAST_EXPECT(!deserializeManifest(st));
        }
    }

    void
    testManifestToString()
    {
        testcase("Manifest: text of a manifest");
        std::string const master = "nHBt9fsb4849WmZiCds4r5TXyBeQjqnH5kzPtqgMAQMgi39YZRPa";
        std::string const signing = "n9KsDYGKhABVc4wK5u3MnVhgPinyJimyKGpr9VJYuBaY8EnJXR2x";

        auto const parsed = deserializeManifest(tokenManifest());
        BEAST_EXPECT(parsed);
        if (!parsed)
            return;
        BEAST_EXPECTS(
            to_string(*parsed) == "Manifest " + master + " (1: " + signing + ")",
            to_string(*parsed));

        // The text of a revocation has the master key only.
        Manifest const revocation(
            std::make_shared<std::string const>(tokenManifest()),
            parsed->masterKey,
            std::nullopt,
            std::numeric_limits<std::uint32_t>::max(),
            "");
        BEAST_EXPECTS(
            to_string(revocation) == "Revocation Manifest " + master, to_string(revocation));

        // A manifest that is not a revocation and has no signing key has no text.
        Manifest const noSigningKey(
            std::make_shared<std::string const>(tokenManifest()),
            parsed->masterKey,
            std::nullopt,
            1,
            "");
        try
        {
            auto const text = to_string(noSigningKey);
            BEAST_EXPECTS(false, text);
        }
        catch (std::runtime_error const& e)
        {
            BEAST_EXPECTS(std::string{e.what()} == "No SigningKey in manifest " + master, e.what());
        }
    }

    void
    testCappedUovKeysHeld()
    {
        testcase("ManifestCache: the uov signing key of each capped manifest stays expanded");
        ManifestCache cache;
        auto const cached = [](jtx::UOVValidatorKey const& key) {
            return uov::detail::isExpansionCached(makeSlice(key.keyForm));
        };
        auto const apply = [&cache](std::string const& serialized) {
            auto m = deserializeManifest(serialized);
            if (!m)
                return ManifestDisposition::Invalid;
            return cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Capped);
        };

        // 65 manifests of 65 master keys, one more than the 64 entries that a cache of
        // bounded size held. The first master key is a uov key.
        auto const firstMaster = jtx::randomUOVValidatorKey();
        auto const firstSigning = jtx::randomUOVValidatorKey();
        auto const firstDisposition = apply(jtx::uovMasterManifest(firstMaster, firstSigning, 1));
        BEAST_EXPECTS(
            firstDisposition == ManifestDisposition::AcceptedProbation,
            to_string(firstDisposition));
        for (int i = 1; i < 65; ++i)
        {
            auto const disposition = apply(
                jtx::uovValidatorManifest(
                    randomKeyPair(KeyType::Secp256k1), jtx::randomUOVValidatorKey(), 1));
            BEAST_EXPECTS(
                disposition == ManifestDisposition::AcceptedProbation, to_string(disposition));
        }

        BEAST_EXPECTS(cached(firstSigning), strHex(firstSigning.seed));
        BEAST_EXPECTS(!cached(firstMaster), strHex(firstMaster.seed));
    }

    void
    testUncappedUovKeysHeld()
    {
        testcase("ManifestCache: an uncapped manifest holds its uov signing key only");
        ManifestCache cache;
        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();

        auto m = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
        if (!BEAST_EXPECT(m))
            return;
        auto const disposition =
            cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        BEAST_EXPECTS(
            uov::detail::isExpansionCached(makeSlice(signing.keyForm)), strHex(signing.seed));
        BEAST_EXPECTS(
            !uov::detail::isExpansionCached(makeSlice(master.keyForm)), strHex(master.seed));
    }

    void
    testLedgerCopyOfAnotherType()
    {
        testcase("applyLedger: an entry of another type at the manifest key is skipped");
        jtx::Account const master{"ledgerCopyMaster", KeyType::Ed25519};
        // A ticket at the key where the manifest of the master key is stored.
        auto const ticket =
            std::make_shared<SLE const>(Keylet{ltTICKET, keylet::manifest(master.pk()).key});
        ManifestLedgerReader const reader = [&](Keylet const&) { return ticket; };

        ManifestCache cache;
        auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
        BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        BEAST_EXPECT(!cache.getSequence(master.pk()));
    }

    void
    testLedgerCopyOfRevokedMaster()
    {
        testcase("applyLedger: no ledger copy of a revoked master key is applied");
        auto const& master = jtx::uovVectorKey(1);
        auto const& signing = jtx::uovVectorKey(0);

        // The cache holds the revocation; the ledger holds an earlier manifest.
        ManifestCache cache;
        auto revocation = deserializeManifest(jtx::uovMasterRevocation(master));
        if (!BEAST_EXPECT(revocation))
            return;
        auto const disposition =
            cache.applyManifest(std::move(*revocation), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        auto const entry = jtx::manifestLedgerEntry(
            keylet::manifest(master.reference),
            calcAccountID(master.reference),
            jtx::uovMasterManifest(master, signing, 1));
        ManifestLedgerReader const reader = [&](Keylet const&) { return entry; };
        auto const accepted = cache.applyLedger(reader, {master.reference}).accepted;
        BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        BEAST_EXPECT(cache.revoked(master.reference));
        BEAST_EXPECT(!cache.getSigningKeyForm(signing.reference));
    }

    void
    testLedgerCopyRefusedSequence()
    {
        testcase("applyLedger: a copy with a refused sequence is not checked again");
        auto const& master = jtx::uovVectorKey(1);
        auto const& signing = jtx::uovVectorKey(0);
        auto const key = keylet::manifest(master.reference);
        auto const manifest = jtx::uovMasterManifest(master, signing, 2);
        ManifestCache cache;

        // A copy with sequence 2 whose master signature does not verify: refused.
        auto const forged = jtx::manifestLedgerEntry(
            key, calcAccountID(master.reference), jtx::forgeMasterSignature(manifest));
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return forged; };
            auto const accepted = cache.applyLedger(reader, {master.reference}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.reference));

        // A later ledger holds a copy with the same sequence that verifies. It is not applied.
        auto const valid = jtx::manifestLedgerEntry(key, calcAccountID(master.reference), manifest);
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return valid; };
            auto const accepted = cache.applyLedger(reader, {master.reference}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.reference));
    }

    void
    testLedgerCopyDoesNotParse()
    {
        testcase("applyLedger: a copy that does not parse is refused");
        jtx::Account const master{"ledgerCopyMaster", KeyType::Ed25519};
        jtx::Account const signing{"ledgerCopySigning", KeyType::Ed25519};

        // A copy whose sfPublicKey has 33 bytes that are a key of no type.
        auto const entry = jtx::manifestLedgerEntry(
            keylet::manifest(master.pk()), master.id(), jtx::makeManifest(master, signing, 1));
        Blob notAKey(33, 0x00);
        notAKey[0] = 0x05;
        entry->setFieldVL(sfPublicKey, notAKey);
        ManifestLedgerReader const reader = [&](Keylet const&) { return entry; };

        ManifestCache cache;
        auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
        BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        BEAST_EXPECT(!cache.getSequence(master.pk()));
    }

    void
    testLedgerCopyUovMasterOtherKey()
    {
        testcase("applyLedger: a copy of a uov master key over a secp256k1 key is refused");
        auto const& master = jtx::uovVectorKey(1);
        auto const signing = randomKeyPair(KeyType::Secp256k1);

        auto const entry = jtx::manifestLedgerEntry(
            keylet::manifest(master.reference),
            calcAccountID(master.reference),
            jtx::uovMasterManifest(master, signing, 2));
        ManifestCache cache;
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return entry; };
            auto const accepted = cache.applyLedger(reader, {master.reference}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.reference));

        // A later ledger holds a copy with the same sequence over a uov signing key. It is
        // not applied.
        auto const valid = jtx::manifestLedgerEntry(
            keylet::manifest(master.reference),
            calcAccountID(master.reference),
            jtx::uovMasterManifest(master, jtx::uovVectorKey(0), 2));
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return valid; };
            auto const accepted = cache.applyLedger(reader, {master.reference}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.reference));
    }

    void
    testLedgerCopyDoesNotParseOnce()
    {
        testcase("applyLedger: a copy that names its key and does not parse is not checked again");
        jtx::Account const master{"ledgerCopyMaster", KeyType::Ed25519};
        jtx::Account const signing{"ledgerCopySigning", KeyType::Ed25519};
        auto const key = keylet::manifest(master.pk());
        auto const manifest = jtx::makeManifest(master, signing, 1);
        ManifestCache cache;

        // A copy with sequence 1 whose sfSigningPubKey has 33 bytes that are a key of no type.
        auto const entry = jtx::manifestLedgerEntry(key, master.id(), manifest);
        Blob notAKey(33, 0x00);
        notAKey[0] = 0x05;
        entry->setFieldVL(sfSigningPubKey, notAKey);
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return entry; };
            auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.pk()));

        // A later ledger holds a copy with the same sequence that verifies. It is not applied.
        auto const valid = jtx::manifestLedgerEntry(key, master.id(), manifest);
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return valid; };
            auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.pk()));
    }

    void
    testLedgerCopyOfAnotherMaster()
    {
        testcase("applyLedger: the signing copy of another account leaves no record");
        jtx::Account const master{"ledgerCopyMaster", KeyType::Ed25519};
        jtx::Account const signing{"ledgerCopySigning", KeyType::Ed25519};
        jtx::Account const otherMaster{"ledgerCopyOtherMaster", KeyType::Ed25519};
        auto const key = keylet::manifest(master.pk());
        ManifestCache cache;

        // The manifest of another master key with sequence 1, stored at the key of `master`,
        // which is its signing key.
        auto const signingCopy = jtx::manifestLedgerEntry(
            key, otherMaster.id(), jtx::makeManifest(otherMaster, master, 1));
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return signingCopy; };
            auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.pk()));

        // A later ledger holds the manifest of `master` with sequence 1 there. It is applied.
        auto const masterCopy =
            jtx::manifestLedgerEntry(key, master.id(), jtx::makeManifest(master, signing, 1));
        {
            ManifestLedgerReader const reader = [&](Keylet const&) { return masterCopy; };
            auto const accepted = cache.applyLedger(reader, {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECTS(
            cache.getSequence(master.pk()) == 1u,
            std::to_string(cache.getSequence(master.pk()).value_or(0)));
    }

    void
    testGossipEntryOfAnotherType()
    {
        testcase("applyGossip: an entry of another type at the manifest key is not applied");
        jtx::Account const master{"gossipMaster", KeyType::Ed25519};
        jtx::Account const signing{"gossipSigning", KeyType::Ed25519};
        // A ticket at the key where the manifest of the master key is stored.
        auto const ticket =
            std::make_shared<SLE const>(Keylet{ltTICKET, keylet::manifest(master.pk()).key});
        std::size_t reads = 0;
        ManifestLedgerReader const reader = [&](Keylet const&) {
            ++reads;
            return ticket;
        };

        ManifestCache cache;
        auto gossip = deserializeManifest(jtx::makeManifest(master, signing, 1));
        if (!BEAST_EXPECT(gossip))
            return;
        auto const disposition =
            cache.applyGossip(reader, std::move(*gossip), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(reads == 1, std::to_string(reads));
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(cache.getSequence(master.pk()) == 1u);
    }

    void
    testGossipEntryDoesNotParse()
    {
        testcase("applyGossip: a copy that does not parse does not stop the gossip");
        jtx::Account const master{"gossipMaster", KeyType::Ed25519};
        jtx::Account const signing{"gossipSigning", KeyType::Ed25519};

        // A copy with a higher sequence whose sfPublicKey has 33 bytes that are a key of no type.
        auto const entry = jtx::manifestLedgerEntry(
            keylet::manifest(master.pk()), master.id(), jtx::makeManifest(master, signing, 2));
        Blob notAKey(33, 0x00);
        notAKey[0] = 0x05;
        entry->setFieldVL(sfPublicKey, notAKey);
        std::size_t reads = 0;
        ManifestLedgerReader const reader = [&](Keylet const&) {
            ++reads;
            return entry;
        };

        ManifestCache cache;
        auto gossip = deserializeManifest(jtx::makeManifest(master, signing, 1));
        if (!BEAST_EXPECT(gossip))
            return;
        auto const disposition =
            cache.applyGossip(reader, std::move(*gossip), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(reads == 1, std::to_string(reads));
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(cache.getSequence(master.pk()) == 1u);
    }

    void
    testGossipLedgerCopyHeldAtApply()
    {
        testcase(
            "applyGossip: a ledger copy that the cache holds at the apply is not applied again");
        TestStopwatch clock;
        ManifestCache cache{
            beast::Journal{beast::Journal::getNullSink()}, kMaxUntrustedCount, clock};
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const secp = randomKeyPair(KeyType::Secp256k1);
        auto const capped = ManifestRateLimitCapPolicy::Capped;

        // The cache holds sequence 1, and the ledger holds sequence 3.
        auto held = deserializeManifest(jtx::uovValidatorManifest(master, jtx::uovKey(0), 1));
        if (!BEAST_EXPECT(held))
            return;
        auto const heldDisposition = cache.applyManifest(std::move(*held), capped);
        BEAST_EXPECTS(
            heldDisposition == ManifestDisposition::AcceptedProbation, to_string(heldDisposition));

        auto const onLedger = base64Decode(
            makeManifestString(master.first, master.second, secp.first, secp.second, 3));
        std::shared_ptr<SLE const> const entry = jtx::manifestLedgerEntry(
            keylet::manifest(master.first), calcAccountID(master.first), onLedger);

        // The reader applies the manifest of the ledger before it returns the entry, as
        // another thread can between the read and the apply.
        auto betweenDisposition = ManifestDisposition::Invalid;
        ManifestLedgerReader const reader = [&](Keylet const&) {
            if (auto m = deserializeManifest(onLedger))
                betweenDisposition = cache.applyManifest(std::move(*m), capped);
            return entry;
        };

        // A peer sends sequence 2 with a new uov signing key. The cache does not store the
        // ledger copy a second time, and applies the manifest of the peer by itself. That gives
        // UntrustedRate: the uov manifest with sequence 1 was stored at the same time.
        auto gossip = deserializeManifest(jtx::uovValidatorManifest(master, jtx::uovKey(1), 2));
        if (!BEAST_EXPECT(gossip))
            return;
        auto const disposition = cache.applyGossip(reader, std::move(*gossip), capped);
        BEAST_EXPECTS(
            betweenDisposition == ManifestDisposition::UntrustedThrottled,
            to_string(betweenDisposition));
        BEAST_EXPECTS(disposition == ManifestDisposition::UntrustedRate, to_string(disposition));
        BEAST_EXPECT(cache.getSequence(master.first) == 3u);
        BEAST_EXPECT(cache.getSigningKey(master.first) == secp.first);
    }

    void
    testManifestHash()
    {
        testcase("Manifest: hash");
        auto const m = deserializeManifest(tokenManifest());
        BEAST_EXPECT(m);
        if (!m)
            return;
        // The first half of the SHA-512 of the bytes "MAN\0" and the 215
        // bytes of the manifest.
        BEAST_EXPECTS(
            to_string(m->hash()) ==
                "EA2F2BE37F4B80F7AAF0FD1261C86590B17FE5F1CC0B468018014699C141D304",
            to_string(m->hash()));
    }

    void
    testManifestDispositionText()
    {
        testcase("ManifestDisposition: text");
        using D = ManifestDisposition;
        auto const expectText = [this](ManifestDisposition disposition, std::string const& text) {
            BEAST_EXPECTS(to_string(disposition) == text, to_string(disposition));
        };
        expectText(D::Accepted, "accepted");
        expectText(D::Stale, "stale");
        expectText(D::BadMasterKey, "badMasterKey");
        expectText(D::BadEphemeralKey, "badEphemeralKey");
        expectText(D::Invalid, "invalid");
        expectText(D::UntrustedCapacity, "untrustedCapacity");
        expectText(D::AcceptedProbation, "acceptedProbation");
        expectText(D::UntrustedThrottled, "untrustedThrottled");
        expectText(D::UntrustedRate, "untrustedRate");
        // A value that names no disposition.
        // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
        expectText(static_cast<ManifestDisposition>(9), "unknown");
    }

    void
    testManifestVectors()
    {
        testcase("Fixed manifests");

        // Ed25519 signatures and RFC 6979 secp256k1 signatures are functions
        // of the key and the message alone, so a manifest made from fixed
        // seeds has fixed bytes.
        struct Vector
        {
            KeyType master;
            KeyType signing;
            char const* manifest;
        };
        static constexpr Vector kVectors[] = {
            {
                .master = KeyType::Ed25519,
                .signing = KeyType::Secp256k1,
                .manifest =
                    "24000000077121ED26F62287F876990BAFAE69073F8A9FA8781E4B8C66A0C22649ACE1242"
                    "D4EC4D673210267A5B3274C5498221B80D49160CB7D9BF4195DDF6521D7FC5B7A58E1328D"
                    "16C57646304402206FD66CE957C13291654333D05A4BBDC8C43A5BB769136914EC92C1380"
                    "833E35402206B852BEA18AFD5683EEBEC0D421C5CFC3B684B95F98A2C952D4736188D9B1E"
                    "2E701240F0D6CD6A3F41ABC8986CCCEA039AB4ADF046C8433936AE66AB09AD3B5C849DB94"
                    "9FE36C09BC53E642A90C6C779F1A4D1091D18B5C3B026B2524E082EEC9D0C0D",
            },
            {
                .master = KeyType::Secp256k1,
                .signing = KeyType::Ed25519,
                .manifest =
                    "2400000007712103DBAA74EDD06C6EC6ADF541D1D4557CF0E61B85BEF35F46CD16CD40EBC"
                    "05DF0CE7321ED1E085173E7DE46E9ECCD0895CA552BA167BE8F87428F250A4CC6DBF01A00"
                    "AB2476406B0F19026AFC3DBF7EC34F8A22F72C675EAE4919575E1AA970F170DA7A985973A"
                    "DA550AE9617E5378FECBFE762E53108123C72A7E364551F66EEBE56109C23027012473045"
                    "022100D44001529B0BE5EE640510B5533903A68C5F74A499117C66B9EF334EF8E192F1022"
                    "04AD9DB283CAF969BE441CDE56734B949AC195D3DED8D63F9CAD0BF54AB2894B0",
            },
        };

        for (auto const& vector : kVectors)
        {
            auto const sk = generateSecretKey(vector.master, generateSeed("master"));
            auto const ssk = generateSecretKey(vector.signing, generateSeed("signing"));
            auto const m = makeManifest(sk, vector.master, ssk, vector.signing, 7);

            auto const hex = strHex(*m.serialized);
            BEAST_EXPECTS(hex == vector.manifest, hex);
            BEAST_EXPECT(m.verify());

            // A changed byte in either signature fails verification.
            for (auto const* field : {&sfSignature, &sfMasterSignature})
            {
                STObject st(sfGeneric);
                SerialIter sit(m.serialized->data(), m.serialized->size());
                st.set(sit);
                auto sig = st.getFieldVL(*field);
                if (!BEAST_EXPECT(!sig.empty()))
                    continue;
                sig.back() ^= 1;
                st.setFieldVL(*field, sig);

                Serializer s;
                st.add(s);
                auto const changed =
                    deserializeManifest(std::string(static_cast<char const*>(s.data()), s.size()));
                BEAST_EXPECT(changed && !changed->verify());
            }
        }
    }

    void
    run() override
    {
        ManifestCache cache;
        {
            testcase("apply");

            auto const skA = randomSecretKey();
            auto const pkA = derivePublicKey(KeyType::Ed25519, skA);
            auto const kpA0 = randomKeyPair(KeyType::Secp256k1);
            auto const kpA1 = randomKeyPair(KeyType::Secp256k1);
            auto const sA0 =
                makeManifest(skA, KeyType::Ed25519, kpA0.second, KeyType::Secp256k1, 0);
            auto const sA1 =
                makeManifest(skA, KeyType::Ed25519, kpA1.second, KeyType::Secp256k1, 1);
            auto const sA2 =
                makeManifest(skA, KeyType::Ed25519, kpA1.second, KeyType::Secp256k1, 2);
            auto const sAMax = makeRevocation(skA, KeyType::Ed25519);

            auto const skB = randomSecretKey();
            auto const kpB0 = randomKeyPair(KeyType::Secp256k1);
            auto const kpB1 = randomKeyPair(KeyType::Secp256k1);
            auto const kpB2 = randomKeyPair(KeyType::Secp256k1);
            auto const sB0 =
                makeManifest(skB, KeyType::Ed25519, kpB0.second, KeyType::Secp256k1, 0);
            auto const sB1 = makeManifest(
                skB,
                KeyType::Ed25519,
                kpB1.second,
                KeyType::Secp256k1,
                1,
                true);  // invalidSig
            auto const sB2 = makeManifest(skB, KeyType::Ed25519, kpB2.second, KeyType::Ed25519, 2);

            auto const fake = *sB2.serialized + '\0';

            // applyManifest should accept new manifests with
            // higher sequence numbers
            auto const seq0 = cache.sequence();
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(cache.sequence() > seq0);

            auto const seq1 = cache.sequence();
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(cache.sequence() == seq1);

            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);

            BEAST_EXPECT(
                cache.applyManifest(clone(sA2), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::BadEphemeralKey);

            // applyManifest should accept manifests with max sequence numbers
            // that revoke the master public key
            BEAST_EXPECT(!cache.revoked(pkA));
            BEAST_EXPECT(sAMax.revoked());
            BEAST_EXPECT(
                cache.applyManifest(clone(sAMax), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sAMax), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(cache.revoked(pkA));

            // applyManifest should reject manifests with invalid signatures
            BEAST_EXPECT(
                cache.applyManifest(clone(sB0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sB0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(!deserializeManifest(fake));
            BEAST_EXPECT(
                cache.applyManifest(clone(sB1), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Invalid);
            BEAST_EXPECT(
                cache.applyManifest(clone(sB2), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);

            auto const sC0 = makeManifest(
                kpB2.second, KeyType::Ed25519, randomSecretKey(), KeyType::Ed25519, 47);
            BEAST_EXPECT(
                cache.applyManifest(clone(sC0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::BadMasterKey);
        }

        testLoadStore(cache);
        testLoadMalformed();
        testGetSignature();
        testGetKeys();
        testValidatorToken();
        testManifestDeserialization();
        testManifestDomainNames();
        testManifestVersioning();
        testUovKeyForms();
        testBytesOutsideTheFields();
        testLoadWithBytesAfterObject();
        testUovValidatorKeysEnabled();
        testUovManifestBound();
        testUovSigningKeyForm();
        testUnlistedUovKeyCache();
        testUntrustedUovUpdateRate();
        testUovUpdateRateAfterUncapped();
        testUovManifestLogKey();
        testManifestCacheLogs();
        testRevokedManifestNotGiven();
        testManifestEquality();
        testManifestEdges();
        testManifestToString();
        testCappedUovKeysHeld();
        testUncappedUovKeysHeld();
        testLedgerCopyOfAnotherType();
        testLedgerCopyOfRevokedMaster();
        testLedgerCopyRefusedSequence();
        testLedgerCopyDoesNotParse();
        testLedgerCopyUovMasterOtherKey();
        testLedgerCopyDoesNotParseOnce();
        testLedgerCopyOfAnotherMaster();
        testGossipEntryOfAnotherType();
        testGossipEntryDoesNotParse();
        testGossipLedgerCopyHeldAtApply();
        testManifestHash();
        testManifestDispositionText();
        testManifestVectors();
    }
};

BEAST_DEFINE_TESTSUITE(Manifest, app, xrpl);

}  // namespace xrpl::test
