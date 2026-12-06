#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/unit_test/SuiteJournal.h>
#include <test/unit_test/utils.h>

#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/Wallet.h>

#include <algorithm>
#include <array>
#include <cassert>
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
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

class Manifest_test : public beast::unit_test::Suite
{
private:
    static PublicKey
    randomNode()
    {
        return derivePublicKey(KeyType::Dilithium, randomSecretKey(KeyType::Dilithium));
    }

    static PublicKey
    randomMasterKey()
    {
        return derivePublicKey(KeyType::Dilithium, randomSecretKey(KeyType::Dilithium));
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
            st,
            HashPrefix::Manifest,
            type,
            invalidSig ? randomSecretKey(KeyType::Dilithium) : sk,
            sfMasterSignature);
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
            st,
            HashPrefix::Manifest,
            type,
            invalidSig ? randomSecretKey(KeyType::Dilithium) : sk,
            sfMasterSignature);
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
            st,
            HashPrefix::Manifest,
            type,
            invalidSig ? randomSecretKey(KeyType::Dilithium) : sk,
            sfMasterSignature);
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
        Manifest m2(m.serialized, m.masterKey, m.signingKey, m.sequence, m.domain);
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
                    return lhs->serialized < rhs->serialized;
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

                loaded.load(*dbCon, "ValidatorManifests", env.current()->rules());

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
                loaded.load(*dbCon, "ValidatorManifests", env.current()->rules());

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
                BEAST_EXPECT(!loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    badManifest,
                    emptyRevocation));

                auto const sk = randomSecretKey(KeyType::Dilithium);
                auto const pk = derivePublicKey(KeyType::Dilithium, sk);
                auto const kp = randomKeyPair(KeyType::Dilithium);

                std::string const cfgManifest = makeManifestString(pk, sk, kp.first, kp.second, 0);

                BEAST_EXPECT(loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    cfgManifest,
                    emptyRevocation));
            }
            {
                // load config revocation
                ManifestCache loaded;
                std::string const emptyManifest;

                std::vector<std::string> const badRevocation = {"bad revocation"};
                BEAST_EXPECT(!loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    emptyManifest,
                    badRevocation));

                auto const sk = randomSecretKey(KeyType::Dilithium);
                auto const keyType = KeyType::Dilithium;
                auto const pk = derivePublicKey(keyType, sk);
                auto const kp = randomKeyPair(KeyType::Dilithium);
                std::vector<std::string> const nonRevocation = {
                    makeManifestString(pk, sk, kp.first, kp.second, 0),
                };

                BEAST_EXPECT(!loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    emptyManifest,
                    nonRevocation));
                BEAST_EXPECT(!loaded.revoked(pk));

                std::vector<std::string> const badSigRevocation = {
                    makeRevocationString(sk, keyType, true),
                };
                BEAST_EXPECT(!loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    emptyManifest,
                    badSigRevocation));
                BEAST_EXPECT(!loaded.revoked(pk));

                std::vector<std::string> const cfgRevocation = {makeRevocationString(sk, keyType)};
                BEAST_EXPECT(loaded.load(
                    *dbCon,
                    "ValidatorManifests",
                    env.current()->rules(),
                    emptyManifest,
                    cfgRevocation));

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
            loaded.load(*dbCon, "ValidatorManifests", env.current()->rules());

            std::size_t count = 0;
            loaded.forEachManifest([&count](Manifest const&) { ++count; });
            BEAST_EXPECTS(count == 0, std::to_string(count));
        }
        std::filesystem::remove(getDatabasePath() / std::filesystem::path(dbName));
    }

    void
    testGetSignature()
    {
        testcase("getSignature");
        auto const sk = randomSecretKey(KeyType::Dilithium);
        auto const pk = derivePublicKey(KeyType::Dilithium, sk);
        auto const kp = randomKeyPair(KeyType::Dilithium);
        auto const m = makeManifest(sk, KeyType::Dilithium, kp.second, KeyType::Dilithium, 0);

        STObject st(sfGeneric);
        st[sfSequence] = 0;
        st[sfPublicKey] = pk;
        st[sfSigningPubKey] = kp.first;
        Serializer ss;
        ss.add32(HashPrefix::Manifest);
        st.addWithoutSigningFields(ss);

        // Verify the ephemeral key signature is valid
        auto const sig = m.getSignature();
        BEAST_EXPECT(sig.has_value() && verify(kp.first, ss.slice(), makeSlice(*sig)));

        // Verify the master key signature is valid
        auto const masterSig = m.getMasterSignature();
        BEAST_EXPECT(!masterSig.empty());
        BEAST_EXPECT(verify(pk, ss.slice(), makeSlice(masterSig)));
    }

    void
    testGetKeys()
    {
        testcase("getKeys");

        ManifestCache cache;
        auto const sk = randomSecretKey(KeyType::Dilithium);
        auto const pk = derivePublicKey(KeyType::Dilithium, sk);

        // getSigningKey should return same key if there is no manifest
        BEAST_EXPECT(cache.getSigningKey(pk) == pk);

        // getSigningKey should return the ephemeral public key
        // for the listed validator master public key
        // getMasterKey should return the listed validator master key
        // for that ephemeral public key
        auto const kp0 = randomKeyPair(KeyType::Dilithium);
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Dilithium, kp0.second, KeyType::Dilithium, 0),
                ManifestRateLimitCapPolicy::Capped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp0.first);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == pk);

        // getSigningKey should return the latest ephemeral public key
        // for the listed validator master public key
        // getMasterKey should only return a master key for the latest
        // ephemeral public key
        auto const kp1 = randomKeyPair(KeyType::Dilithium);
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Dilithium, kp1.second, KeyType::Dilithium, 1),
                ManifestRateLimitCapPolicy::Capped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp1.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);

        // getSigningKey and getMasterKey should fail if a new manifest is
        // applied with the same signing key but a higher sequence
        BEAST_EXPECT(
            ManifestDisposition::BadEphemeralKey ==
            cache.applyManifest(
                makeManifest(sk, KeyType::Dilithium, kp1.second, KeyType::Dilithium, 2),
                ManifestRateLimitCapPolicy::Capped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp1.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);

        // getSigningKey should return std::nullopt for a revoked master public
        // key getMasterKey should return std::nullopt for an ephemeral public
        // key from a revoked master public key
        BEAST_EXPECT(
            ManifestDisposition::Accepted ==
            cache.applyManifest(
                makeRevocation(sk, KeyType::Dilithium), ManifestRateLimitCapPolicy::Capped));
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
        {
            // the secret must be hex of a 32-byte or a Dilithium-sized key
            auto const tokenWithSecret = [](std::string const& secretHex) {
                json::Value token;
                token["manifest"] = "manifest";
                token["validation_secret_key"] = secretHex;
                return std::vector<std::string>{base64Encode(to_string(token))};
            };
            BEAST_EXPECT(!loadValidatorToken(tokenWithSecret("not hex")));
            BEAST_EXPECT(!loadValidatorToken(tokenWithSecret(std::string(66, '1'))));
            BEAST_EXPECT(loadValidatorToken(tokenWithSecret(std::string(64, '1'))));
            BEAST_EXPECT(loadValidatorToken(
                tokenWithSecret(std::string(2 * SecretKey::kDilithiumSize, '1'))));
        }
    }

    void
    testManifestVersioning()
    {
        // A legacy pair (Ed25519 master, secp256k1 signing key) and a Dilithium pair.
        std::array<std::pair<KeyType, KeyType>, 2> const keyPairs{
            std::pair{KeyType::Ed25519, KeyType::Secp256k1},
            std::pair{KeyType::Dilithium, KeyType::Dilithium},
        };

        for (auto const& [masterType, signingType] : keyPairs)
        {
            testcase << "Versioning (" << to_string(masterType) << " + " << to_string(signingType)
                     << ")";

            auto const sk = generateSecretKey(masterType, randomSeed());
            auto const pk = derivePublicKey(masterType, sk);

            auto const ssk = generateSecretKey(signingType, randomSeed());
            auto const spk = derivePublicKey(signingType, ssk);

            auto const buildManifestObject = [&](std::uint16_t version) {
                STObject st(sfGeneric);
                st[sfSequence] = 3;
                st[sfPublicKey] = pk;
                st[sfSigningPubKey] = spk;

                if (version != 0)
                    st[sfVersion] = version;

                sign(st, HashPrefix::Manifest, masterType, sk, sfMasterSignature);
                sign(st, HashPrefix::Manifest, signingType, ssk);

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
    }

    void
    testManifestDeserialization()
    {
        std::array<KeyType, 3> const keyTypes{
            KeyType::Ed25519,
            KeyType::Secp256k1,
            KeyType::Dilithium,
        };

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
                        BEAST_EXPECT(manifest->serialized == m);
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
                        BEAST_EXPECT(manifest->serialized == m);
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
                        BEAST_EXPECT(manifest->serialized == m);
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

                        sign(st, HashPrefix::Manifest, keyType, sk);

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
                        BEAST_EXPECT(manifest->serialized == m);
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

        // A uov key is made from a 32 byte seed; any 32 random bytes are one.
        auto const seedOf = [] { return randomSecretKey(); };
        auto const formOf = [](SecretKey const& seed) {
            return *pq::publicKeyFromSeed(pq::KeyType::UovIp, Slice(seed.data(), seed.size()));
        };
        auto const serialize = [](STObject const& st) {
            Serializer s;
            st.add(s);
            return std::string(static_cast<char const*>(s.data()), s.size());
        };
        auto const uovSign = [](STObject& st, SecretKey const& seed, SF_VL const& field) {
            Serializer data;
            data.add32(HashPrefix::Manifest);
            st.addWithoutSigningFields(data);
            st[field] = makeSlice(
                *pq::sign(pq::KeyType::UovIp, Slice(seed.data(), seed.size()), data.slice()));
        };
        auto const referenceOf = [](Blob const& form) {
            return PublicKey(makeSlice(pq::makeValidatorReference(makeSlice(form))));
        };

        // A secp256k1 master with a uov signing key, as a validator's.
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signingSeed = seedOf();
        auto const signingForm = formOf(signingSeed);
        STObject st(sfGeneric);
        st[sfSequence] = 1;
        st[sfPublicKey] = master.first;
        st[sfSigningPubKey] = makeSlice(signingForm);
        uovSign(st, signingSeed, sfSignature);
        sign(st, HashPrefix::Manifest, KeyType::Secp256k1, master.second, sfMasterSignature);
        auto const validator = serialize(st);

        // Within a peer's manifest bound, and above the bound of a manifest in a list.
        BEAST_EXPECT(validator.size() <= kMaxManifestBytes);
        BEAST_EXPECT(!deserializeManifest(
            makeSlice(validator), EnabledAlgorithms::alwaysEnabled(), journal));
        {
            auto const m = deserializeManifest(validator);
            BEAST_EXPECT(m && m->verify());
            BEAST_EXPECT(m && m->masterKey == master.first && !m->masterKeyForm);
            BEAST_EXPECT(m && m->signingKey == referenceOf(signingForm));
            BEAST_EXPECT(m && m->signingKeyForm && *m->signingKeyForm == signingForm);
        }

        // A changed uov signature does not verify.
        {
            STObject tampered = st;
            auto sig = tampered.getFieldVL(sfSignature);
            sig.front() ^= 0x01;
            tampered[sfSignature] = makeSlice(sig);
            auto const m = deserializeManifest(serialize(tampered), journal);
            BEAST_EXPECT(m && !m->verify());
        }

        // A uov master with a uov signing key, as a publisher's, fits the bound.
        auto const masterSeed = seedOf();
        auto const masterForm = formOf(masterSeed);
        STObject pub(sfGeneric);
        pub[sfSequence] = 1;
        pub[sfPublicKey] = makeSlice(masterForm);
        pub[sfSigningPubKey] = makeSlice(signingForm);
        pub[sfDomain] = makeSlice(std::string("example.com"));
        uovSign(pub, signingSeed, sfSignature);
        uovSign(pub, masterSeed, sfMasterSignature);
        auto const publisher = serialize(pub);
        BEAST_EXPECT(publisher.size() <= kMaxManifestBytes);
        BEAST_EXPECT(deserializeManifest(publisher));
        BEAST_EXPECT(!deserializeManifest(
            makeSlice(publisher), EnabledAlgorithms::alwaysEnabled(), journal));
        {
            auto const m = deserializeManifest(publisher, journal);
            BEAST_EXPECT(m && m->verify());
            BEAST_EXPECT(m && m->masterKey == referenceOf(masterForm));
            BEAST_EXPECT(m && m->masterKeyForm && *m->masterKeyForm == masterForm);
            BEAST_EXPECT(m && publicKeyType(m->masterKey) == KeyType::UOV);
        }

        // The master signature is checked with the master's key form.
        {
            STObject wrongMaster = pub;
            uovSign(wrongMaster, signingSeed, sfMasterSignature);
            auto const m = deserializeManifest(serialize(wrongMaster), journal);
            BEAST_EXPECT(m && !m->verify());
        }

        // A uov master revokes itself.
        {
            STObject revocation(sfGeneric);
            revocation[sfSequence] = std::numeric_limits<std::uint32_t>::max();
            revocation[sfPublicKey] = makeSlice(masterForm);
            uovSign(revocation, masterSeed, sfMasterSignature);
            auto const m = deserializeManifest(serialize(revocation), journal);
            BEAST_EXPECT(m && m->revoked() && m->verify());
        }
    }

    void
    testUovValidatorKeysEnabled()
    {
        testcase("validatorKeysEnabled: uov signing key");
        // Rules keeps a reference to its presets, so they outlive it.
        using Amendments = std::unordered_set<uint256, beast::Uhash<>>;
        Amendments const none;
        Amendments const uovSet{featureQuantumUOV};
        Rules const uov{uovSet};
        Rules const off{none};

        auto const signing = jtx::randomUOVValidatorKey();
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
            auto const master = jtx::randomUOVValidatorKey();
            auto const uovSigned = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECT(uovSigned && uovSigned->masterKey == master.reference);
            BEAST_EXPECT(uovSigned && validatorKeysEnabled(*uovSigned, uov));
            BEAST_EXPECT(uovSigned && !validatorKeysEnabled(*uovSigned, off));

            for (auto const signingType : {KeyType::Secp256k1, KeyType::Ed25519})
            {
                auto const m = deserializeManifest(
                    jtx::uovMasterManifest(master, randomKeyPair(signingType), 1));
                BEAST_EXPECT(m && m->masterKeyForm && m->verify());
                BEAST_EXPECT(m && !validatorKeysEnabled(*m, uov));
            }

            STObject revocation(sfGeneric);
            revocation[sfSequence] = std::numeric_limits<std::uint32_t>::max();
            revocation[sfPublicKey] = makeSlice(master.keyForm);
            Serializer data;
            data.add32(HashPrefix::Manifest);
            revocation.addWithoutSigningFields(data);
            revocation[sfMasterSignature] = makeSlice(jtx::uovSign(master, data.slice()));
            Serializer serialized;
            revocation.add(serialized);
            auto const revoked = deserializeManifest(
                std::string(static_cast<char const*>(serialized.data()), serialized.size()));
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
            BEAST_EXPECT(m && validatorKeysEnabled(*m, Rules{none}));
        }

        // A key field that holds a 33 byte uov validator reference holds no
        // key form: QuantumUOV does not enable it as a master key or as a
        // signing key.
        {
            auto const reference0 =
                strUnHex("F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7");
            auto const reference1 =
                strUnHex("F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4");
            BEAST_EXPECT(reference0 && reference1);
            if (!reference0 || !reference1)
                return;
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            // No key signs for a reference: its signature field holds 64 zero bytes.
            Blob const noSignature(64);

            STObject asMaster(sfGeneric);
            asMaster[sfSequence] = 1;
            asMaster[sfPublicKey] = makeSlice(*reference1);
            asMaster[sfSigningPubKey] = secp.first;
            sign(asMaster, HashPrefix::Manifest, KeyType::Secp256k1, secp.second);
            asMaster[sfMasterSignature] = makeSlice(noSignature);
            {
                auto const m = deserializeManifest(asMaster);
                BEAST_EXPECT(m);
                if (!m)
                    return;
                BEAST_EXPECTS(m->masterKey.slice() == makeSlice(*reference1), strHex(m->masterKey));
                BEAST_EXPECT(!m->masterKeyForm);
                BEAST_EXPECT(!manifestKeysEnabled(*m, true, true));
            }

            STObject asSigning(sfGeneric);
            asSigning[sfSequence] = 1;
            asSigning[sfPublicKey] = secp.first;
            asSigning[sfSigningPubKey] = makeSlice(*reference0);
            asSigning[sfSignature] = makeSlice(noSignature);
            sign(
                asSigning,
                HashPrefix::Manifest,
                KeyType::Secp256k1,
                secp.second,
                sfMasterSignature);
            {
                auto const m = deserializeManifest(asSigning);
                BEAST_EXPECT(m && m->signingKey);
                if (!m || !m->signingKey)
                    return;
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                BEAST_EXPECTS(m->signingKey->slice() == makeSlice(*reference0), to_string(*m));
                BEAST_EXPECT(!m->signingKeyForm);
                BEAST_EXPECT(!manifestKeysEnabled(*m, true, true));
            }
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
            BEAST_EXPECT(manifestKeysEnabled(*m, false, true));
            BEAST_EXPECT(manifestKeysEnabled(*m, true, true));
            BEAST_EXPECT(!manifestKeysEnabled(*m, true, false));
            BEAST_EXPECT(!manifestKeysEnabled(*m, false, false));
        }

        // A dilithium master over a secp256k1 signing key is accepted only where dilithium keys
        // are, whatever QuantumUOV is.
        {
            auto const dilithium = randomKeyPair(KeyType::Dilithium);
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            STObject st(sfGeneric);
            st[sfSequence] = 1;
            st[sfPublicKey] = dilithium.first;
            st[sfSigningPubKey] = secp.first;
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, secp.second);
            sign(st, HashPrefix::Manifest, KeyType::Dilithium, dilithium.second, sfMasterSignature);
            auto const m = deserializeManifest(st);
            BEAST_EXPECT(m && m->verify());
            if (!m)
                return;
            BEAST_EXPECT(manifestKeysEnabled(*m, true, false));
            BEAST_EXPECT(manifestKeysEnabled(*m, true, true));
            BEAST_EXPECT(!manifestKeysEnabled(*m, false, true));
            BEAST_EXPECT(!manifestKeysEnabled(*m, false, false));
        }
    }

    void
    testUovManifestBound()
    {
        testcase("Manifest bound: uov keys with QuantumUOV");
        // Rules keeps a reference to its presets, so they outlive it.
        using Amendments = std::unordered_set<uint256, beast::Uhash<>>;
        Amendments const none;
        Amendments const uovSet{featureQuantumUOV};
        Rules const uov{uovSet};
        Rules const off{none};

        BEAST_EXPECT(maxManifestBytes(uov) == kMaxManifestBytes);
        BEAST_EXPECT(maxManifestBytes(off) == 358);

        // A uov master and a uov signing key with a 128 byte domain: the largest manifest. It
        // has no sfVersion: only version 0 is read, and a default field is not serialized.
        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();
        STObject st(sfGeneric);
        st[sfSequence] = 1;
        st[sfPublicKey] = makeSlice(master.keyForm);
        st[sfSigningPubKey] = makeSlice(signing.keyForm);
        std::string const domain = std::string(63, 'a') + "." + std::string(60, 'b') + ".com";
        BEAST_EXPECT(domain.size() == 128);
        st[sfDomain] = makeSlice(domain);
        Serializer data;
        data.add32(HashPrefix::Manifest);
        st.addWithoutSigningFields(data);
        st[sfSignature] = makeSlice(jtx::uovSign(signing, data.slice()));
        st[sfMasterSignature] = makeSlice(jtx::uovSign(master, data.slice()));
        Serializer s;
        st.add(s);
        BEAST_EXPECTS(s.size() == 93604, std::to_string(s.size()));
        BEAST_EXPECT(s.size() <= kMaxManifestBytes);

        BEAST_EXPECT(
            deserializeManifest(s.slice(), uov, beast::Journal{beast::Journal::getNullSink()}));
        BEAST_EXPECT(
            !deserializeManifest(s.slice(), off, beast::Journal{beast::Journal::getNullSink()}));
    }

    void
    testUovSigningKeyForm()
    {
        testcase("ManifestCache: uov key form of a validator reference");
        ManifestCache cache;
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const first = jtx::randomUOVValidatorKey();
        auto const second = jtx::randomUOVValidatorKey();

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
            BEAST_EXPECTS(!text.contains(toBase58(TokenType::NodePublic, first.reference)), text);
        }

        BEAST_EXPECT(
            apply(jtx::uovValidatorManifest(master, first, 1)) == ManifestDisposition::Accepted);
        {
            auto const form = cache.getSigningKeyForm(first.reference);
            BEAST_EXPECT(form && *form == first.keyForm);
            // The cache shares the key form it holds; it makes no copy per caller.
            BEAST_EXPECT(form && form == cache.getSigningKeyForm(first.reference));
            BEAST_EXPECT(cache.getMasterKey(first.reference) == master.first);
            BEAST_EXPECT(cache.getSigningKey(master.first) == first.reference);
        }

        // A rotated key no longer resolves; the new one does.
        BEAST_EXPECT(
            apply(jtx::uovValidatorManifest(master, second, 2)) == ManifestDisposition::Accepted);
        BEAST_EXPECT(!cache.getSigningKeyForm(first.reference));
        {
            auto const form = cache.getSigningKeyForm(second.reference);
            BEAST_EXPECT(form && *form == second.keyForm);
        }

        // A revoked master key's last signing key no longer resolves.
        BEAST_EXPECT(
            apply(base64Decode(makeRevocationString(master.second, KeyType::Secp256k1))) ==
            ManifestDisposition::Accepted);
        BEAST_EXPECT(!cache.getSigningKeyForm(second.reference));

        // A key that is not uov has no key form.
        auto const classicalMaster = randomKeyPair(KeyType::Secp256k1);
        auto const classical = randomKeyPair(KeyType::Secp256k1);
        BEAST_EXPECT(
            apply(base64Decode(makeManifestString(
                classicalMaster.first,
                classicalMaster.second,
                classical.first,
                classical.second,
                1))) == ManifestDisposition::Accepted);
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

        // A verified manifest of an unlisted validator caches its uov key.
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = jtx::randomUOVValidatorKey();
        BEAST_EXPECT(!pq::isExpansionCached(makeSlice(signing.keyForm)));
        BEAST_EXPECT(
            apply(jtx::uovValidatorManifest(master, signing, 1)) == ManifestDisposition::Accepted);
        BEAST_EXPECT(pq::isExpansionCached(makeSlice(signing.keyForm)));

        // A manifest whose uov signature does not verify caches nothing.
        auto const other = jtx::randomUOVValidatorKey();
        jtx::UOVValidatorKey const forged{
            .seed = signing.seed,
            .keyForm = other.keyForm,
            .reference = other.reference,
        };
        BEAST_EXPECT(
            apply(jtx::uovValidatorManifest(randomKeyPair(KeyType::Secp256k1), forged, 1)) ==
            ManifestDisposition::Invalid);
        BEAST_EXPECT(!pq::isExpansionCached(makeSlice(other.keyForm)));
    }

    void
    testManifestDomainNames()
    {
        testcase("Manifest Domain Names");

        auto const sk1 = generateSecretKey(KeyType::Dilithium, randomSeed());
        auto const pk1 = derivePublicKey(KeyType::Dilithium, sk1);

        auto const sk2 = generateSecretKey(KeyType::Dilithium, randomSeed());
        auto const pk2 = derivePublicKey(KeyType::Dilithium, sk2);

        auto const test = [&](std::string domain) {
            STObject st(sfGeneric);
            st[sfSequence] = 7;
            st[sfPublicKey] = pk1;
            st[sfDomain] = makeSlice(domain);
            st[sfSigningPubKey] = pk2;

            sign(st, HashPrefix::Manifest, KeyType::Dilithium, sk1, sfMasterSignature);
            sign(st, HashPrefix::Manifest, KeyType::Dilithium, sk2);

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

        // A new master key, the same manifest again, and a new signing key.
        expectApply(cache, a0, capped, D::Accepted);
        expectApply(cache, a0, capped, D::Stale);
        expectApply(cache, a1, capped, D::Accepted);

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
        expectApply(cache, makeRevocation(skA, KeyType::Ed25519), capped, D::Accepted);
        BEAST_EXPECT(cache.revoked(pkA));

        // A signing key that is the master key of a cached manifest.
        auto const skE = randomSecretKey();
        expectApply(
            cache,
            makeManifest(skE, KeyType::Ed25519, randomSecretKey(), KeyType::Secp256k1, 1),
            capped,
            D::Accepted);
        expectApply(
            cache,
            makeManifest(randomSecretKey(), KeyType::Ed25519, skE, KeyType::Ed25519, 1),
            capped,
            D::BadEphemeralKey);
    }

    void
    testUntrustedCap()
    {
        testcase("ManifestCache: cap of untrusted master keys");
        using D = ManifestDisposition;
        auto const capped = ManifestRateLimitCapPolicy::Capped;
        auto const uncapped = ManifestRateLimitCapPolicy::Uncapped;

        // A cache that keeps one untrusted master key. The sink takes every
        // severity, so the log lines of a refusal are written.
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache cache{beast::Journal{sink}, 1};

        // A manifest of `master` with a new signing key.
        auto const manifestOf = [this](SecretKey const& master, int seq) {
            return makeManifest(
                master, KeyType::Ed25519, randomSecretKey(), KeyType::Secp256k1, seq);
        };
        auto const sk1 = randomSecretKey();
        auto const sk2 = randomSecretKey();
        auto const pk2 = derivePublicKey(KeyType::Ed25519, sk2);
        auto const second = manifestOf(sk2, 1);

        // The first untrusted key takes the one place; a second is refused.
        expectApply(cache, manifestOf(sk1, 1), capped, D::Accepted);
        expectApply(cache, second, capped, D::UntrustedCapacity);
        BEAST_EXPECT(!cache.getSequence(pk2));

        // An uncapped manifest and a newer manifest of a cached key pass.
        expectApply(cache, second, uncapped, D::Accepted);
        BEAST_EXPECT(cache.getSequence(pk2) == 1U);
        expectApply(cache, manifestOf(sk1, 2), capped, D::Accepted);

        // An uncapped manifest of the counted key frees its place for one
        // new key, and no more.
        expectApply(cache, manifestOf(sk1, 3), uncapped, D::Accepted);
        expectApply(cache, manifestOf(randomSecretKey(), 1), capped, D::Accepted);
        expectApply(cache, manifestOf(randomSecretKey(), 1), capped, D::UntrustedCapacity);

        // With the two refusals above, 9'998 more make 10'000: the count at
        // which the cache warns of the refusals.
        auto const refusedManifest = manifestOf(randomSecretKey(), 1);
        int refused = 0;
        for (int i = 0; i < 9'998; ++i)
        {
            if (cache.applyManifest(clone(refusedManifest), capped) == D::UntrustedCapacity)
                ++refused;
        }
        BEAST_EXPECTS(refused == 9'998, std::to_string(refused));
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
            Manifest const m(tokenManifest(), parsed->masterKey, std::nullopt, 1, "");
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

            Manifest m(
                std::string(static_cast<char const*>(s.data()), s.size()),
                master.first,
                signing.reference,
                1,
                "");
            m.signingKeyForm = std::make_shared<Blob const>(signing.keyForm);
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
            tokenManifest(),
            parsed->masterKey,
            std::nullopt,
            std::numeric_limits<std::uint32_t>::max(),
            "");
        BEAST_EXPECTS(
            to_string(revocation) == "Revocation Manifest " + master, to_string(revocation));

        // A manifest that is not a revocation and has no signing key has no text.
        Manifest const noSigningKey(tokenManifest(), parsed->masterKey, std::nullopt, 1, "");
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
    testPromoteToTrusted()
    {
        testcase("ManifestCache: promoteToTrusted holds the uov keys again");
        ManifestCache cache;
        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();
        auto const held = [](jtx::UOVValidatorKey const& key) {
            return pq::isExpansionCached(makeSlice(key.keyForm));
        };

        // An uncapped manifest holds the expansions of its uov keys.
        auto m = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
        BEAST_EXPECT(m);
        if (!m)
            return;
        auto const disposition =
            cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(held(signing));
        BEAST_EXPECT(held(master));

        cache.releaseExpandedKey(master.reference);
        BEAST_EXPECT(!held(signing));
        BEAST_EXPECT(!held(master));

        // A master key with no manifest in the cache: nothing is held.
        auto const unknown =
            strUnHex("F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7");
        BEAST_EXPECT(unknown);
        if (!unknown)
            return;
        cache.promoteToTrusted(PublicKey{makeSlice(*unknown)});
        BEAST_EXPECT(!held(signing));
        BEAST_EXPECT(!held(master));

        // The master key of the cached manifest: both keys are held again.
        cache.promoteToTrusted(master.reference);
        BEAST_EXPECT(held(signing));
        BEAST_EXPECT(held(master));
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
        // A value that names no disposition. 7 is the largest value the type holds.
        // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
        expectText(static_cast<ManifestDisposition>(7), "unknown");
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

            auto const hex = strHex(m.serialized);
            BEAST_EXPECTS(hex == vector.manifest, hex);
            BEAST_EXPECT(m.verify());

            // A changed byte in either signature fails verification.
            for (auto const* field : {&sfSignature, &sfMasterSignature})
            {
                STObject st(sfGeneric);
                SerialIter sit(m.serialized.data(), m.serialized.size());
                st.set(sit);
                auto sig = st.getFieldVL(*field);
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

            auto const skA = randomSecretKey(KeyType::Dilithium);
            auto const pkA = derivePublicKey(KeyType::Dilithium, skA);
            auto const kpA0 = randomKeyPair(KeyType::Dilithium);
            auto const kpA1 = randomKeyPair(KeyType::Dilithium);
            auto const sA0 =
                makeManifest(skA, KeyType::Dilithium, kpA0.second, KeyType::Dilithium, 0);
            auto const sA1 =
                makeManifest(skA, KeyType::Dilithium, kpA1.second, KeyType::Dilithium, 1);
            auto const sA2 =
                makeManifest(skA, KeyType::Dilithium, kpA1.second, KeyType::Dilithium, 2);
            auto const sAMax = makeRevocation(skA, KeyType::Dilithium);

            auto const skB = randomSecretKey(KeyType::Dilithium);
            auto const kpB0 = randomKeyPair(KeyType::Dilithium);
            auto const kpB1 = randomKeyPair(KeyType::Dilithium);
            auto const kpB2 = randomKeyPair(KeyType::Dilithium);
            auto const sB0 =
                makeManifest(skB, KeyType::Dilithium, kpB0.second, KeyType::Dilithium, 0);
            auto const sB1 = makeManifest(
                skB,
                KeyType::Dilithium,
                kpB1.second,
                KeyType::Dilithium,
                1,
                true);  // invalidSig
            auto const sB2 =
                makeManifest(skB, KeyType::Dilithium, kpB2.second, KeyType::Dilithium, 2);

            auto const fake = sB2.serialized + '\0';

            // applyManifest should accept new manifests with
            // higher sequence numbers
            auto const seq0 = cache.sequence();
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(cache.sequence() > seq0);

            auto const seq1 = cache.sequence();
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(cache.sequence() == seq1);

            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);

            BEAST_EXPECT(
                cache.applyManifest(clone(sA2), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::BadEphemeralKey);

            // applyManifest should accept manifests with max sequence numbers
            // that revoke the master public key
            BEAST_EXPECT(!cache.revoked(pkA));
            BEAST_EXPECT(sAMax.revoked());
            BEAST_EXPECT(
                cache.applyManifest(clone(sAMax), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sAMax), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA1), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(
                cache.applyManifest(clone(sA0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(cache.revoked(pkA));

            // applyManifest should reject manifests with invalid signatures
            BEAST_EXPECT(
                cache.applyManifest(clone(sB0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(
                cache.applyManifest(clone(sB0), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Stale);
            BEAST_EXPECT(!deserializeManifest(fake));
            BEAST_EXPECT(
                cache.applyManifest(clone(sB1), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Invalid);
            BEAST_EXPECT(
                cache.applyManifest(clone(sB2), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);

            auto const sC0 = makeManifest(
                kpB2.second,
                KeyType::Dilithium,
                randomSecretKey(KeyType::Dilithium),
                KeyType::Dilithium,
                47);
            BEAST_EXPECT(
                cache.applyManifest(clone(sC0), ManifestRateLimitCapPolicy::Capped) ==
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
        testUovValidatorKeysEnabled();
        testUovManifestBound();
        testUovSigningKeyForm();
        testUnlistedUovKeyCache();
        testManifestCacheLogs();
        testUntrustedCap();
        testManifestEdges();
        testManifestToString();
        testPromoteToTrusted();
        testManifestHash();
        testManifestDispositionText();
        testManifestVectors();
    }
};

BEAST_DEFINE_TESTSUITE(Manifest, app, xrpl);

}  // namespace xrpl::test
