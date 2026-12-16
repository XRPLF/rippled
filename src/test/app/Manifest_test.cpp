#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/unit_test/utils.h>

#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/scope.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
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

    std::string
    makeRevocationString(SecretKey const& sk, KeyType type, bool invalidSig = false)
    {
        return base64Encode(buildRevocation(sk, type, invalidSig).serialized);
    }

    Manifest
    buildRevocation(SecretKey const& sk, KeyType type, bool invalidSig = false)
    {
        auto const pk = derivePublicKey(type, sk);
        auto manifest =
            deserializeManifest(makeRevocation(pk, invalidSig ? randomSecretKey() : sk));
        if (!manifest)
            Throw<std::runtime_error>("Could not create a revocation manifest");
        BEAST_EXPECT(invalidSig ^ manifest->verify());
        return std::move(*manifest);
    }

    Manifest
    buildManifest(
        SecretKey const& sk,
        KeyType type,
        SecretKey const& ssk,
        KeyType stype,
        int seq,
        bool invalidSig = false)
    {
        auto const pk = derivePublicKey(type, sk);
        auto const spk = derivePublicKey(stype, ssk);
        auto manifest = deserializeManifest(
            makeManifest(pk, invalidSig ? randomSecretKey() : sk, spk, ssk, seq));
        if (!manifest)
            Throw<std::runtime_error>("Could not create a manifest");
        STObject const st(SerialIter{makeSlice(manifest->serialized)}, sfGeneric);
        BEAST_EXPECT(verify(st, HashPrefix::Manifest, spk));
        BEAST_EXPECT(invalidSig ^ verify(st, HashPrefix::Manifest, pk, sfMasterSignature));
        BEAST_EXPECT(invalidSig ^ manifest->verify());
        return std::move(*manifest);
    }

    static Manifest
    clone(Manifest const& m)
    {
        Manifest m2(m.serialized, m.masterKey, m.signingKey, m.sequence, m.domain);
        return m2;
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

                std::string const cfgManifest =
                    base64Encode(makeManifest(pk, sk, kp.first, kp.second, 0));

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
                    base64Encode(makeManifest(pk, sk, kp.first, kp.second, 0)),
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
        auto const m = buildManifest(sk, KeyType::Ed25519, kp.second, KeyType::Secp256k1, 0);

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
    testMakeManifestKeys()
    {
        testcase("makeManifest signs with the key its secret derives");

        // One Ed25519 secret as both secrets: each signature is made with the
        // key the secret derives, so the two signatures are identical.
        auto const sk = randomSecretKey();
        auto const masterKey = derivePublicKey(KeyType::Ed25519, sk);
        auto const signingKey = randomKeyPair(KeyType::Ed25519).first;
        {
            auto const m = deserializeManifest(makeManifest(masterKey, sk, signingKey, sk, 1));
            BEAST_EXPECT(m.has_value());
            if (m)
            {
                auto const sig = m->getSignature();
                BEAST_EXPECT(sig.has_value());
                if (sig)
                    BEAST_EXPECT(strHex(*sig) == strHex(m->getMasterSignature()));
                BEAST_EXPECT(!m->verify());
            }
        }

        // A signing secret that does not match the signing key fails verify().
        {
            auto const m =
                deserializeManifest(makeManifest(masterKey, sk, signingKey, randomSecretKey(), 1));
            BEAST_EXPECT(m.has_value());
            if (m)
                BEAST_EXPECT(!m->verify());
        }

        // makeRevocation signs with the key its secret derives, not the given key.
        {
            auto const otherKey = randomKeyPair(KeyType::Ed25519).first;
            auto const m = deserializeManifest(makeRevocation(otherKey, sk));
            BEAST_EXPECT(m.has_value());
            if (m)
            {
                auto const expected = sign(
                    KeyType::Ed25519,
                    sk,
                    makeSlice(manifestSigningData(makeRevocationFields(otherKey))));
                BEAST_EXPECT(strHex(expected) == strHex(m->getMasterSignature()));
                BEAST_EXPECT(!m->verify());
            }
        }
    }

    void
    testMakeManifestRevokedSequenceRefused()
    {
        auto const sk = randomSecretKey();
        auto const masterKey = derivePublicKey(KeyType::Ed25519, sk);
        auto const signing = randomKeyPair(KeyType::Ed25519);
        auto const seq = std::numeric_limits<std::uint32_t>::max();

        expectInvalidArgument(
            [&] { makeManifestFields(masterKey, signing.first, seq); },
            "makeManifestFields revoked sequence");
        expectInvalidArgument(
            [&] { makeManifest(masterKey, sk, signing.first, signing.second, seq); },
            "makeManifest revoked sequence");
    }

    void
    testMakeManifestBadDomainRefused()
    {
        auto const sk = randomSecretKey();
        auto const masterKey = derivePublicKey(KeyType::Ed25519, sk);
        auto const signing = randomKeyPair(KeyType::Ed25519);
        std::string const domain = "-bad.example";

        expectInvalidArgument(
            [&] { makeManifestFields(masterKey, signing.first, 1, domain); },
            "makeManifestFields bad domain");
        expectInvalidArgument(
            [&] { makeManifest(masterKey, sk, signing.first, signing.second, 1, domain); },
            "makeManifest bad domain");
    }

    void
    testMakeManifestSameKeysRefused()
    {
        auto const sk = randomSecretKey();
        auto const masterKey = derivePublicKey(KeyType::Ed25519, sk);

        expectInvalidArgument(
            [&] { makeManifestFields(masterKey, masterKey, 1); }, "makeManifestFields same keys");
        expectInvalidArgument(
            [&] { makeManifest(masterKey, sk, masterKey, sk, 1); }, "makeManifest same keys");
    }

    // Passes when f throws std::invalid_argument; fails with what otherwise.
    template <class F>
    void
    expectInvalidArgument(F const& f, std::string const& what)
    {
        try
        {
            f();
            fail(what + ": no exception", __FILE__, __LINE__);
        }
        catch (std::invalid_argument const&)
        {
            pass();
        }
        catch (std::exception const& e)
        {
            fail(what + ": " + e.what(), __FILE__, __LINE__);
        }
    }

    void
    testMakeManifestRefusals()
    {
        testcase("makeManifest refusals");

        testMakeManifestRevokedSequenceRefused();
        testMakeManifestBadDomainRefused();
        testMakeManifestSameKeysRefused();
    }

    void
    testMakeManifestDomain()
    {
        testcase("makeManifest domain");

        // A domain is carried into the manifest and covered by both signatures.
        {
            auto const sk = randomSecretKey();
            auto const masterKey = derivePublicKey(KeyType::Ed25519, sk);
            auto const signing = randomKeyPair(KeyType::Ed25519);
            auto const m = deserializeManifest(
                makeManifest(masterKey, sk, signing.first, signing.second, 1, "example.com"));
            BEAST_EXPECT(m.has_value());
            if (m)
            {
                BEAST_EXPECT(m->domain == "example.com");
                BEAST_EXPECT(m->verify());
            }
        }

        // secp256k1 keys and a 128-character domain give the largest manifest.
        {
            auto const sk = generateSecretKey(KeyType::Secp256k1, randomSeed());
            auto const masterKey = derivePublicKey(KeyType::Secp256k1, sk);
            auto const signing = randomKeyPair(KeyType::Secp256k1);
            std::string const domain = std::string(63, 'a') + "." + std::string(60, 'b') + ".com";
            BEAST_EXPECT(domain.size() == 128);
            auto const serialized =
                makeManifest(masterKey, sk, signing.first, signing.second, 1, domain);
            BEAST_EXPECT(serialized.size() <= kMaxManifestBytes);
            auto const m = deserializeManifest(serialized);
            BEAST_EXPECT(m.has_value());
            if (m)
            {
                BEAST_EXPECT(m->domain == domain);
                BEAST_EXPECT(m->verify());
            }
        }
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
                buildManifest(sk, KeyType::Ed25519, kp0.second, KeyType::Secp256k1, 0),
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
                buildManifest(sk, KeyType::Ed25519, kp1.second, KeyType::Secp256k1, 1),
                ManifestRateLimitCapPolicy::Uncapped));
        BEAST_EXPECT(cache.getSigningKey(pk) == kp1.first);
        BEAST_EXPECT(cache.getMasterKey(kp1.first) == pk);
        BEAST_EXPECT(cache.getMasterKey(kp0.first) == kp0.first);

        // getSigningKey and getMasterKey should fail if a new manifest is
        // applied with the same signing key but a higher sequence
        BEAST_EXPECT(
            ManifestDisposition::BadEphemeralKey ==
            cache.applyManifest(
                buildManifest(sk, KeyType::Ed25519, kp1.second, KeyType::Secp256k1, 2),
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
                buildRevocation(sk, KeyType::Ed25519), ManifestRateLimitCapPolicy::Uncapped));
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
        BEAST_EXPECT(!deserializeManifest(validator, journal, kMaxListedValidatorManifestBytes));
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
            auto const m = deserializeManifest(serialize(tampered), journal, kMaxManifestBytes);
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
        BEAST_EXPECT(!deserializeManifest(publisher, journal, kMaxClassicalManifestBytes));
        {
            auto const m = deserializeManifest(publisher, journal, kMaxManifestBytes);
            BEAST_EXPECT(m && m->verify());
            BEAST_EXPECT(m && m->masterKey == referenceOf(masterForm));
            BEAST_EXPECT(m && m->masterKeyForm && *m->masterKeyForm == masterForm);
            BEAST_EXPECT(m && publicKeyType(m->masterKey) == KeyType::UOV);
        }

        // The master signature is checked with the master's key form.
        {
            STObject wrongMaster = pub;
            uovSign(wrongMaster, signingSeed, sfMasterSignature);
            auto const m = deserializeManifest(serialize(wrongMaster), journal, kMaxManifestBytes);
            BEAST_EXPECT(m && !m->verify());
        }

        // A uov master revokes itself.
        {
            STObject revocation(sfGeneric);
            revocation[sfSequence] = std::numeric_limits<std::uint32_t>::max();
            revocation[sfPublicKey] = makeSlice(masterForm);
            uovSign(revocation, masterSeed, sfMasterSignature);
            auto const m = deserializeManifest(serialize(revocation), journal, kMaxManifestBytes);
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
            auto const m = deserializeManifest(
                makeManifest(master.first, master.second, secp.first, secp.second, 1));
            BEAST_EXPECT(m && validatorKeysEnabled(*m, Rules{none}));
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
        BEAST_EXPECT(maxManifestBytes(off) == kMaxClassicalManifestBytes);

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

        BEAST_EXPECT(deserializeManifest(
            s.slice(), beast::Journal{beast::Journal::getNullSink()}, maxManifestBytes(uov)));
        BEAST_EXPECT(!deserializeManifest(
            s.slice(), beast::Journal{beast::Journal::getNullSink()}, maxManifestBytes(off)));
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
            apply(makeManifest(
                classicalMaster.first,
                classicalMaster.second,
                classical.first,
                classical.second,
                1)) == ManifestDisposition::Accepted);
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
        // The cache holds the manifest of a new unlisted key in probation.
        BEAST_EXPECT(
            apply(jtx::uovValidatorManifest(master, signing, 1)) ==
            ManifestDisposition::AcceptedProbation);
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
            auto const m = buildManifest(sk, vector.master, ssk, vector.signing, 7);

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
                buildManifest(skA, KeyType::Ed25519, kpA0.second, KeyType::Secp256k1, 0);
            auto const sA1 =
                buildManifest(skA, KeyType::Ed25519, kpA1.second, KeyType::Secp256k1, 1);
            auto const sA2 =
                buildManifest(skA, KeyType::Ed25519, kpA1.second, KeyType::Secp256k1, 2);
            auto const sAMax = buildRevocation(skA, KeyType::Ed25519);

            auto const skB = randomSecretKey();
            auto const kpB0 = randomKeyPair(KeyType::Secp256k1);
            auto const kpB1 = randomKeyPair(KeyType::Secp256k1);
            auto const kpB2 = randomKeyPair(KeyType::Secp256k1);
            auto const sB0 =
                buildManifest(skB, KeyType::Ed25519, kpB0.second, KeyType::Secp256k1, 0);
            auto const sB1 = buildManifest(
                skB,
                KeyType::Ed25519,
                kpB1.second,
                KeyType::Secp256k1,
                1,
                true);  // invalidSig
            auto const sB2 = buildManifest(skB, KeyType::Ed25519, kpB2.second, KeyType::Ed25519, 2);

            auto const fake = sB2.serialized + '\0';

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

            auto const sC0 = buildManifest(
                kpB2.second, KeyType::Ed25519, randomSecretKey(), KeyType::Ed25519, 47);
            BEAST_EXPECT(
                cache.applyManifest(clone(sC0), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::BadMasterKey);
        }

        testLoadStore(cache);
        testLoadMalformed();
        testGetSignature();
        testMakeManifestKeys();
        testMakeManifestRefusals();
        testMakeManifestDomain();
        testGetKeys();
        testValidatorToken();
        testManifestDeserialization();
        testManifestDomainNames();
        testManifestVersioning();
        testManifestVectors();
        testUovKeyForms();
        testUovValidatorKeysEnabled();
        testUovManifestBound();
        testUovSigningKeyForm();
        testUnlistedUovKeyCache();
    }
};

BEAST_DEFINE_TESTSUITE(Manifest, app, xrpl);

}  // namespace xrpl::test
