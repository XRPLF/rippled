
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>
#include <test/unit_test/FileDirGuard.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/detail/ProtocolMessage.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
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
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <boost/asio/buffer.hpp>
#include <boost/beast/core/multi_buffer.hpp>
#include <boost/system/detail/error_code.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

class ValidatorList_test : public beast::unit_test::Suite
{
private:
    struct Validator
    {
        PublicKey masterPublic;
        PublicKey signingPublic;
        std::string manifest;
    };

    // The type of every validator key the tests make; unset keeps the defaults (ed25519 master
    // keys, secp256k1 node and signing keys).
    std::optional<KeyType> validatorKeyType_;

    [[nodiscard]] PublicKey
    randomNode() const
    {
        auto const type = validatorKeyType_.value_or(KeyType::Secp256k1);
        return derivePublicKey(type, randomSecretKey(type));
    }

    [[nodiscard]] PublicKey
    randomMasterKey() const
    {
        auto const type = validatorKeyType_.value_or(KeyType::Ed25519);
        return derivePublicKey(type, randomSecretKey(type));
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

        if (seq != std::numeric_limits<std::uint32_t>::max())
        {
            st[sfSigningPubKey] = spk;
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            sign(st, HashPrefix::Manifest, *publicKeyType(spk), ssk);
        }

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        sign(st, HashPrefix::Manifest, *publicKeyType(pk), sk, sfMasterSignature);

        Serializer s;
        st.add(s);

        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    static std::string
    makeRevocationString(PublicKey const& pk, SecretKey const& sk)
    {
        STObject st(sfGeneric);
        st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
        st[sfPublicKey] = pk;

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        sign(st, HashPrefix::Manifest, *publicKeyType(pk), sk, sfMasterSignature);

        Serializer s;
        st.add(s);

        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    [[nodiscard]] Validator
    randomValidator() const
    {
        auto const masterType = validatorKeyType_.value_or(KeyType::Ed25519);
        auto const secret = randomSecretKey(masterType);
        auto const masterPublic = derivePublicKey(masterType, secret);
        auto const signingKeys = randomKeyPair(validatorKeyType_.value_or(KeyType::Secp256k1));
        return {
            .masterPublic = masterPublic,
            .signingPublic = signingKeys.first,
            .manifest = base64Encode(
                makeManifestString(masterPublic, secret, signingKeys.first, signingKeys.second, 1)),
        };
    }

    static std::string
    makeList(
        std::vector<Validator> const& validators,
        std::size_t sequence,
        std::size_t validUntil,
        std::optional<std::size_t> validFrom = {})
    {
        std::string data = "{\"sequence\":" + std::to_string(sequence) +
            ",\"expiration\":" + std::to_string(validUntil);
        if (validFrom)
            data += ",\"effective\":" + std::to_string(*validFrom);
        data += ",\"validators\":[";

        for (auto const& val : validators)
        {
            data += R"({"validation_public_key":")" + strHex(val.masterPublic) +
                R"(","manifest":")" + val.manifest + "\"},";
        }

        data.pop_back();
        data += "]}";
        return base64Encode(data);
    }

    static std::string
    signList(std::string const& blob, std::pair<PublicKey, SecretKey> const& keys)
    {
        auto const data = base64Decode(blob);
        return strHex(sign(keys.first, keys.second, makeSlice(data)));
    }

    static HashSet<NodeID>
    asNodeIDs(std::initializer_list<PublicKey> const& pks)
    {
        HashSet<NodeID> res;
        res.reserve(pks.size());
        for (auto const& pk : pks)
            res.insert(calcNodeID(pk));
        return res;
    }

    void
    checkResult(
        ValidatorList::PublisherListStats const& result,
        PublicKey pubKey,
        ListDisposition expectedWorst,
        ListDisposition expectedBest)
    {
        BEAST_EXPECT(
            result.bestDisposition() > ListDisposition::SameSequence ||
            (result.publisherKey && *result.publisherKey == pubKey));
        BEAST_EXPECT(result.bestDisposition() == expectedBest);
        BEAST_EXPECT(result.worstDisposition() == expectedWorst);
    }

    void
    testGenesisQuorum()
    {
        testcase("Genesis Quorum");

        ManifestCache manifests;
        jtx::Env env(*this);
        auto& app = env.app();
        {
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys->quorum() == 1);
        }
        {
            std::size_t minQuorum = 0;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal,
                minQuorum);
            BEAST_EXPECT(trustedKeys->quorum() == minQuorum);
        }
    }

    void
    testConfigLoad()
    {
        testcase("Config Load");

        jtx::Env env(*this, jtx::envconfig(), nullptr, beast::Severity::Disabled);
        auto& app = env.app();
        std::vector<std::string> const emptyCfgKeys;
        std::vector<std::string> const emptyCfgPublishers;

        auto const localSigningKeys = randomKeyPair(KeyType::Secp256k1);
        auto const localSigningPublicOuter = localSigningKeys.first;
        auto const localSigningSecret = localSigningKeys.second;
        auto const localMasterSecret = randomSecretKey();
        auto const localMasterPublic = derivePublicKey(KeyType::Ed25519, localMasterSecret);

        std::string const cfgManifest(makeManifestString(
            localMasterPublic, localMasterSecret, localSigningPublicOuter, localSigningSecret, 1));

        auto const format = [](PublicKey const& publicKey, char const* comment = nullptr) {
            auto ret = toBase58(TokenType::NodePublic, publicKey);

            if (comment)
                ret += comment;

            return ret;
        };

        std::vector<PublicKey> configList;
        configList.reserve(8);

        while (configList.size() != 8)
            configList.push_back(randomNode());

        // Correct configuration
        std::vector<std::string> cfgKeys({
            format(configList[0]),
            format(configList[1], " Comment"),
            format(configList[2], " Multi Word Comment"),
            format(configList[3], "    Leading Whitespace"),
            format(configList[4], " Trailing Whitespace    "),
            format(configList[5], "    Leading & Trailing Whitespace    "),
            format(configList[6], "    Leading, Trailing & Internal    Whitespace    "),
            format(configList[7], "    "),
        });

        {
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            // Correct (empty) configuration
            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, emptyCfgPublishers));

            // load local validator key with or without manifest
            BEAST_EXPECT(
                trustedKeys->load(localSigningPublicOuter, emptyCfgKeys, emptyCfgPublishers));
            BEAST_EXPECT(trustedKeys->listed(localSigningPublicOuter));

            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            manifests.applyManifest(
                *deserializeManifest(cfgManifest), ManifestRateLimitCapPolicy::Capped);
            // NOLINTEND(bugprone-unchecked-optional-access)
            BEAST_EXPECT(
                trustedKeys->load(localSigningPublicOuter, emptyCfgKeys, emptyCfgPublishers));

            BEAST_EXPECT(trustedKeys->listed(localMasterPublic));
            BEAST_EXPECT(trustedKeys->listed(localSigningPublicOuter));
        }
        {
            // load should add validator keys from config
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            BEAST_EXPECT(trustedKeys->load({}, cfgKeys, emptyCfgPublishers));

            for (auto const& n : configList)
                BEAST_EXPECT(trustedKeys->listed(n));

            // load should accept Ed25519 master public keys
            auto const masterNode1 = randomMasterKey();
            auto const masterNode2 = randomMasterKey();

            std::vector<std::string> const cfgMasterKeys(
                {format(masterNode1), format(masterNode2, " Comment")});
            BEAST_EXPECT(trustedKeys->load({}, cfgMasterKeys, emptyCfgPublishers));
            BEAST_EXPECT(trustedKeys->listed(masterNode1));
            BEAST_EXPECT(trustedKeys->listed(masterNode2));

            // load should reject invalid config keys
            BEAST_EXPECT(!trustedKeys->load({}, {"NotAPublicKey"}, emptyCfgPublishers));
            BEAST_EXPECT(!trustedKeys->load({}, {format(randomNode(), "!")}, emptyCfgPublishers));

            // load terminates when encountering an invalid entry
            auto const goodKey = randomNode();
            BEAST_EXPECT(!trustedKeys->load(
                {}, {format(randomNode(), "!"), format(goodKey)}, emptyCfgPublishers));
            BEAST_EXPECT(!trustedKeys->listed(goodKey));
        }
        {
            // local validator key on config list
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            auto const localSigningPublic =
                parseBase58<PublicKey>(TokenType::NodePublic, cfgKeys.front());

            BEAST_EXPECT(trustedKeys->load(localSigningPublic, cfgKeys, emptyCfgPublishers));
            BEAST_EXPECT(trustedKeys->localPublicKey() == localSigningPublic);
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECT(trustedKeys->listed(*localSigningPublic));
            for (auto const& n : configList)
                BEAST_EXPECT(trustedKeys->listed(n));
        }
        {
            // local validator key not on config list
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            auto const localSigningPublic = randomNode();
            BEAST_EXPECT(trustedKeys->load(localSigningPublic, cfgKeys, emptyCfgPublishers));

            BEAST_EXPECT(trustedKeys->localPublicKey() == localSigningPublic);
            BEAST_EXPECT(trustedKeys->listed(localSigningPublic));
            for (auto const& n : configList)
                BEAST_EXPECT(trustedKeys->listed(n));
        }
        {
            // local validator key (with manifest) not on config list
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            manifests.applyManifest(
                *deserializeManifest(cfgManifest), ManifestRateLimitCapPolicy::Capped);
            // NOLINTEND(bugprone-unchecked-optional-access)

            BEAST_EXPECT(trustedKeys->load(localSigningPublicOuter, cfgKeys, emptyCfgPublishers));

            BEAST_EXPECT(trustedKeys->localPublicKey() == localMasterPublic);
            BEAST_EXPECT(trustedKeys->listed(localSigningPublicOuter));
            BEAST_EXPECT(trustedKeys->listed(localMasterPublic));
            for (auto const& n : configList)
                BEAST_EXPECT(trustedKeys->listed(n));
        }
        {
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            // load should reject invalid validator list signing keys
            std::vector<std::string> badPublishers({"NotASigningKey"});
            BEAST_EXPECT(!trustedKeys->load({}, emptyCfgKeys, badPublishers));

            // load should reject validator list signing keys with invalid
            // encoding
            std::vector<PublicKey> const keys(
                {randomMasterKey(), randomMasterKey(), randomMasterKey()});
            badPublishers.clear();
            for (auto const& key : keys)
                badPublishers.push_back(toBase58(TokenType::NodePublic, key));

            BEAST_EXPECT(!trustedKeys->load({}, emptyCfgKeys, badPublishers));
            for (auto const& key : keys)
                BEAST_EXPECT(!trustedKeys->trustedPublisher(key));

            // load should reject a validator list signing key that is hex of
            // 33 bytes with a first byte that no key has
            badPublishers = {"04" + std::string(64, '0')};
            BEAST_EXPECT(!trustedKeys->load({}, emptyCfgKeys, badPublishers));

            // load should accept valid validator list publisher keys
            std::vector<std::string> cfgPublishers;
            cfgPublishers.reserve(keys.size());
            for (auto const& key : keys)
                cfgPublishers.push_back(strHex(key));

            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers));
            for (auto const& key : keys)
                BEAST_EXPECT(trustedKeys->trustedPublisher(key));
            BEAST_EXPECT(trustedKeys->getListThreshold() == (keys.size() / 2) + 1);
        }
        {
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            std::vector<PublicKey> const keys(
                {randomMasterKey(), randomMasterKey(), randomMasterKey(), randomMasterKey()});
            std::vector<std::string> cfgPublishers;
            cfgPublishers.reserve(keys.size());
            for (auto const& key : keys)
                cfgPublishers.push_back(strHex(key));

            // explicitly set the list threshold
            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers, std::size_t(2)));
            for (auto const& key : keys)
                BEAST_EXPECT(trustedKeys->trustedPublisher(key));
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
        }
        {
            // Attempt to load a publisher key that has been revoked.
            // Should fail
            ManifestCache valManifests;
            ManifestCache pubManifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                valManifests,
                pubManifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            auto const pubRevokedSecret = randomSecretKey();
            auto const pubRevokedPublic = derivePublicKey(KeyType::Ed25519, pubRevokedSecret);
            auto const pubRevokedSigning = randomKeyPair(KeyType::Secp256k1);
            // make this manifest revoked (seq num = max)
            //  -- thus should not be loaded
            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            pubManifests.applyManifest(
                *deserializeManifest(makeManifestString(
                    pubRevokedPublic,
                    pubRevokedSecret,
                    pubRevokedSigning.first,
                    pubRevokedSigning.second,
                    std::numeric_limits<std::uint32_t>::max())),
                ManifestRateLimitCapPolicy::Capped);
            // NOLINTEND(bugprone-unchecked-optional-access)

            // these two are not revoked (and not in the manifest cache at all.)
            auto const legitKey1 = randomMasterKey();
            auto const legitKey2 = randomMasterKey();

            std::vector<std::string> const cfgPublishers = {
                strHex(pubRevokedPublic),
                strHex(legitKey1),
                strHex(legitKey2),
            };
            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers));

            BEAST_EXPECT(!trustedKeys->trustedPublisher(pubRevokedPublic));
            BEAST_EXPECT(trustedKeys->trustedPublisher(legitKey1));
            BEAST_EXPECT(trustedKeys->trustedPublisher(legitKey2));
            // 2 is the threshold for 3 publishers (even though 1 is revoked)
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
        }
        {
            // One (of two) publisher keys has been revoked, the user had
            // explicitly set validator list threshold to 2.
            ManifestCache valManifests;
            ManifestCache pubManifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                valManifests,
                pubManifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            auto const pubRevokedSecret = randomSecretKey();
            auto const pubRevokedPublic = derivePublicKey(KeyType::Ed25519, pubRevokedSecret);
            auto const pubRevokedSigning = randomKeyPair(KeyType::Secp256k1);
            // make this manifest revoked (seq num = max)
            //  -- thus should not be loaded
            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            pubManifests.applyManifest(
                *deserializeManifest(makeManifestString(
                    pubRevokedPublic,
                    pubRevokedSecret,
                    pubRevokedSigning.first,
                    pubRevokedSigning.second,
                    std::numeric_limits<std::uint32_t>::max())),
                ManifestRateLimitCapPolicy::Capped);
            // NOLINTEND(bugprone-unchecked-optional-access)

            // this one is not revoked (and not in the manifest cache at all.)
            auto const legitKey = randomMasterKey();

            std::vector<std::string> const cfgPublishers = {
                strHex(pubRevokedPublic),
                strHex(legitKey),
            };
            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers, std::size_t(2)));

            BEAST_EXPECT(!trustedKeys->trustedPublisher(pubRevokedPublic));
            BEAST_EXPECT(trustedKeys->trustedPublisher(legitKey));
            // 2 is the threshold, as requested in configuration
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
        }
    }

    void
    testApplyLists()
    {
        testcase("Apply list");
        using namespace std::chrono_literals;

        std::string const siteUri = "testApplyList.test";

        auto const checkAvailable =
            [this](
                auto const& trustedKeys,
                auto const& hexPublic,
                auto const& manifest,
                auto const version,
                std::vector<std::pair<std::string, std::string>> const& expected) {
                auto const available = trustedKeys->getAvailable(hexPublic);

                BEAST_EXPECT(!version || available);
                if (available)
                {
                    auto const& a = *available;
                    BEAST_EXPECT(a[jss::public_key] == hexPublic);
                    BEAST_EXPECT(a[jss::manifest] == manifest);
                    // Because multiple lists were processed, the version was
                    // overridden
                    BEAST_EXPECT(a[jss::version] == version);
                    if (version == 1)
                    {
                        BEAST_EXPECT(expected.size() == 1);
                        BEAST_EXPECT(a[jss::blob] == expected[0].first);
                        BEAST_EXPECT(a[jss::signature] == expected[0].second);
                        BEAST_EXPECT(!a.isMember(jss::blobs_v2));
                    }
                    else if (BEAST_EXPECT(a.isMember(jss::blobs_v2)))
                    {
                        BEAST_EXPECT(!a.isMember(jss::blob));
                        BEAST_EXPECT(!a.isMember(jss::signature));
                        auto const& blobsV2 = a[jss::blobs_v2];
                        BEAST_EXPECT(blobsV2.isArray() && blobsV2.size() == expected.size());

                        for (unsigned int i = 0; i < expected.size(); ++i)
                        {
                            BEAST_EXPECT(blobsV2[i][jss::blob] == expected[i].first);
                            BEAST_EXPECT(blobsV2[i][jss::signature] == expected[i].second);
                        }
                    }
                }
            };

        ManifestCache manifests;
        jtx::Env env(*this);
        auto& app = env.app();
        auto trustedKeys = std::make_unique<ValidatorList>(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            app.config().legacy(Sections::kDatabasePath),
            env.journal);

        auto const expectTrusted = [this, &trustedKeys](std::vector<Validator> const& list) {
            for (auto const& val : list)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(trustedKeys->listed(val.signingPublic));
            }
        };

        auto const expectUntrusted = [this, &trustedKeys](std::vector<Validator> const& list) {
            for (auto const& val : list)
            {
                BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->listed(val.signingPublic));
            }
        };

        auto const publisherSecret = randomSecretKey();
        auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
        auto const hexPublic = strHex(publisherPublic.begin(), publisherPublic.end());
        auto const pubSigningKeys1 = randomKeyPair(KeyType::Secp256k1);
        auto const manifest1 = base64Encode(makeManifestString(
            publisherPublic, publisherSecret, pubSigningKeys1.first, pubSigningKeys1.second, 1));

        std::vector<std::string> const cfgPublisherKeys({strHex(publisherPublic)});
        std::vector<std::string> const emptyCfgKeys;

        BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublisherKeys));

        std::map<std::size_t, std::vector<Validator>> const lists = [this] {
            static constexpr auto kListSize = 20;
            static constexpr auto kNumLists = 9;
            std::map<std::size_t, std::vector<Validator>> lists;
            // 1-based to correspond with the individually named blobs below.
            for (auto i = 1; i <= kNumLists; ++i)
            {
                auto& list = lists[i];
                list.reserve(kListSize);
                while (list.size() < kListSize)
                    list.push_back(randomValidator());
            }
            return lists;
        }();

        // Attempt an expired list (fail) and a single list (succeed)
        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const version = 1;
        auto const sequence1 = 1;
        auto const expiredblob =
            makeList(lists.at(1), sequence1, env.timeKeeper().now().time_since_epoch().count());
        auto const expiredSig = signList(expiredblob, pubSigningKeys1);

        NetClock::time_point const validUntil = env.timeKeeper().now() + 3600s;
        auto const sequence2 = 2;
        auto const blob2 = makeList(lists.at(2), sequence2, validUntil.time_since_epoch().count());
        auto const sig2 = signList(blob2, pubSigningKeys1);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {
                    {.blob = expiredblob, .signature = expiredSig, .manifest = {}},
                    {.blob = blob2, .signature = sig2, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Expired,
            ListDisposition::Accepted);

        expectTrusted(lists.at(2));

        checkAvailable(trustedKeys, hexPublic, manifest1, version, {{blob2, sig2}});

        // Do not apply future lists, but process them
        auto const version2 = 2;
        auto const sequence7 = 7;
        auto const effective7 = validUntil - 60s;
        auto const expiration7 = effective7 + 3600s;
        auto const blob7 = makeList(
            lists.at(7),
            sequence7,
            expiration7.time_since_epoch().count(),
            effective7.time_since_epoch().count());
        auto const sig7 = signList(blob7, pubSigningKeys1);

        auto const sequence8 = 8;
        auto const effective8 = expiration7 - 60s;
        auto const expiration8 = effective8 + 3600s;
        auto const blob8 = makeList(
            lists.at(8),
            sequence8,
            expiration8.time_since_epoch().count(),
            effective8.time_since_epoch().count());
        auto const sig8 = signList(blob8, pubSigningKeys1);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version2,
                {
                    {.blob = blob7, .signature = sig7, .manifest = {}},
                    {.blob = blob8, .signature = sig8, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Pending,
            ListDisposition::Pending);

        expectUntrusted(lists.at(7));
        expectUntrusted(lists.at(8));

        // Do not apply out-of-order future list, but process it
        auto const sequence6 = 6;
        auto const effective6 = effective7 - 60s;
        auto const expiration6 = effective6 + 3600s;
        auto const blob6 = makeList(
            lists.at(6),
            sequence6,
            expiration6.time_since_epoch().count(),
            effective6.time_since_epoch().count());
        auto const sig6 = signList(blob6, pubSigningKeys1);

        // Process future list that is overridden by a later list
        auto const sequence6a = 5;
        auto const effective6a = effective6 + 60s;
        auto const expiration6a = effective6a + 3600s;
        auto const blob6a = makeList(
            lists.at(5),
            sequence6a,
            expiration6a.time_since_epoch().count(),
            effective6a.time_since_epoch().count());
        auto const sig6a = signList(blob6a, pubSigningKeys1);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {
                    {.blob = blob6a, .signature = sig6a, .manifest = {}},
                    {.blob = blob6, .signature = sig6, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Pending,
            ListDisposition::Pending);

        expectUntrusted(lists.at(6));
        expectTrusted(lists.at(2));

        // Do not apply re-process lists known future sequence numbers

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {
                    {.blob = blob7, .signature = sig7, .manifest = {}},
                    {.blob = blob6, .signature = sig6, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::KnownSequence,
            ListDisposition::KnownSequence);

        expectUntrusted(lists.at(6));
        expectUntrusted(lists.at(7));
        expectTrusted(lists.at(2));

        // try empty or mangled manifest
        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                "",
                version,
                {
                    {.blob = blob7, .signature = sig7, .manifest = {}},
                    {.blob = blob6, .signature = sig6, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Invalid,
            ListDisposition::Invalid);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                base64Encode("not a manifest"),
                version,
                {
                    {.blob = blob7, .signature = sig7, .manifest = {}},
                    {.blob = blob6, .signature = sig6, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Invalid,
            ListDisposition::Invalid);

        // do not use list from untrusted publisher
        auto const untrustedType = validatorKeyType_.value_or(KeyType::Ed25519);
        auto const untrustedSecret = randomSecretKey(untrustedType);
        auto const untrustedManifest = base64Encode(makeManifestString(
            derivePublicKey(untrustedType, untrustedSecret),
            untrustedSecret,
            pubSigningKeys1.first,
            pubSigningKeys1.second,
            1));

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                untrustedManifest,
                version,
                {{.blob = blob2, .signature = sig2, .manifest = {}}},
                siteUri),
            publisherPublic,
            ListDisposition::Untrusted,
            ListDisposition::Untrusted);

        // do not use list with unhandled version
        auto const badVersion = 666;
        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                badVersion,
                {{.blob = blob2, .signature = sig2, .manifest = {}}},
                siteUri),
            publisherPublic,
            ListDisposition::UnsupportedVersion,
            ListDisposition::UnsupportedVersion);

        // apply list with highest sequence number
        auto const sequence3 = 3;
        auto const blob3 = makeList(lists.at(3), sequence3, validUntil.time_since_epoch().count());
        auto const sig3 = signList(blob3, pubSigningKeys1);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {{.blob = blob3, .signature = sig3, .manifest = {}}},
                siteUri),
            publisherPublic,
            ListDisposition::Accepted,
            ListDisposition::Accepted);

        expectUntrusted(lists.at(1));
        expectUntrusted(lists.at(2));
        expectTrusted(lists.at(3));

        // Note that blob6a is not present, because it was dropped during
        // processing
        checkAvailable(
            trustedKeys,
            hexPublic,
            manifest1,
            2,
            {{blob3, sig3}, {blob6, sig6}, {blob7, sig7}, {blob8, sig8}});

        // do not re-apply lists with past or current sequence numbers
        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {
                    {.blob = blob2, .signature = sig2, .manifest = {}},
                    {.blob = blob3, .signature = sig3, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Stale,
            ListDisposition::SameSequence);

        // apply list with new publisher key updated by manifest. Also send some
        // old lists along with the old manifest
        auto const pubSigningKeys2 = randomKeyPair(KeyType::Secp256k1);
        auto const manifest2 = base64Encode(makeManifestString(
            publisherPublic, publisherSecret, pubSigningKeys2.first, pubSigningKeys2.second, 2));

        auto const sequence4 = 4;
        auto const blob4 = makeList(lists.at(4), sequence4, validUntil.time_since_epoch().count());
        auto const sig4 = signList(blob4, pubSigningKeys2);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest2,
                version,
                {
                    {.blob = blob2, .signature = sig2, .manifest = manifest1},
                    {.blob = blob3, .signature = sig3, .manifest = manifest1},
                    {.blob = blob4, .signature = sig4, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Stale,
            ListDisposition::Accepted);

        expectUntrusted(lists.at(2));
        expectUntrusted(lists.at(3));
        expectTrusted(lists.at(4));

        checkAvailable(
            trustedKeys,
            hexPublic,
            manifest2,
            2,
            {{blob4, sig4}, {blob6, sig6}, {blob7, sig7}, {blob8, sig8}});

        auto const sequence5 = 5;
        auto const blob5 = makeList(lists.at(5), sequence5, validUntil.time_since_epoch().count());
        auto const badSig = signList(blob5, pubSigningKeys1);
        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {{.blob = blob5, .signature = badSig, .manifest = {}}},
                siteUri),
            publisherPublic,
            ListDisposition::Invalid,
            ListDisposition::Invalid);

        expectUntrusted(lists.at(2));
        expectUntrusted(lists.at(3));
        expectTrusted(lists.at(4));
        expectUntrusted(lists.at(5));

        // Reprocess the pending list, but the signature is no longer valid
        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest1,
                version,
                {
                    {.blob = blob7, .signature = sig7, .manifest = {}},
                    {.blob = blob8, .signature = sig8, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Invalid,
            ListDisposition::Invalid);

        expectTrusted(lists.at(4));
        expectUntrusted(lists.at(7));
        expectUntrusted(lists.at(8));

        // Automatically rotate the first pending already processed list using
        // updateTrusted. Note that the timekeeper is NOT moved, so the close
        // time will be ahead of the test's wall clock
        trustedKeys->updateTrusted(
            {},
            effective6 + 1s,
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter());

        expectUntrusted(lists.at(3));
        expectTrusted(lists.at(6));

        checkAvailable(
            trustedKeys, hexPublic, manifest2, 2, {{blob6, sig6}, {blob7, sig7}, {blob8, sig8}});

        // Automatically rotate the LAST pending list using updateTrusted,
        // bypassing blob7. Note that the timekeeper IS moved, so the provided
        // close time will be behind the test's wall clock, and thus the wall
        // clock is used.
        env.timeKeeper().set(effective8);
        trustedKeys->updateTrusted(
            {},
            effective8 + 1s,
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter());

        expectUntrusted(lists.at(6));
        expectUntrusted(lists.at(7));
        expectTrusted(lists.at(8));

        checkAvailable(trustedKeys, hexPublic, manifest2, 2, {{blob8, sig8}});

        // resign the pending list with new key and validate it, but it's
        // already valid Also try reprocessing the pending list with an
        // explicit manifest
        // - it is still invalid
        auto const sig82 = signList(blob8, pubSigningKeys2);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                manifest2,
                version,
                {
                    {.blob = blob8, .signature = sig8, .manifest = manifest1},
                    {.blob = blob8, .signature = sig82, .manifest = {}},
                },
                siteUri),
            publisherPublic,
            ListDisposition::Invalid,
            ListDisposition::SameSequence);

        expectTrusted(lists.at(8));

        checkAvailable(trustedKeys, hexPublic, manifest2, 2, {{blob8, sig8}});

        // do not apply list with revoked publisher key
        // applied list is removed due to revoked publisher key
        auto const signingKeysMax = randomKeyPair(KeyType::Secp256k1);
        auto const maxManifest =
            base64Encode(makeRevocationString(publisherPublic, publisherSecret));

        auto const sequence9 = 9;
        auto const blob9 = makeList(lists.at(9), sequence9, validUntil.time_since_epoch().count());
        auto const sig9 = signList(blob9, signingKeysMax);

        checkResult(
            trustedKeys->applyLists(
                env.current()->rules(),
                maxManifest,
                version,
                {{.blob = blob9, .signature = sig9, .manifest = {}}},
                siteUri),
            publisherPublic,
            ListDisposition::Untrusted,
            ListDisposition::Untrusted);

        BEAST_EXPECT(!trustedKeys->trustedPublisher(publisherPublic));
        for (auto const& [num, list] : lists)
        {
            (void)num;
            expectUntrusted(list);
        }

        checkAvailable(trustedKeys, hexPublic, manifest2, 0, {});
    }

    void
    testGetAvailable()
    {
        testcase("GetAvailable");
        using namespace std::chrono_literals;

        std::string const siteUri = "testApplyList.test";

        ManifestCache manifests;
        jtx::Env env(*this);
        auto& app = env.app();
        auto trustedKeys = std::make_unique<ValidatorList>(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            app.config().legacy(Sections::kDatabasePath),
            env.journal);

        auto const publisherSecret = randomSecretKey();
        auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
        auto const hexPublic = strHex(publisherPublic.begin(), publisherPublic.end());
        auto const pubSigningKeys1 = randomKeyPair(KeyType::Secp256k1);
        auto const manifest = base64Encode(makeManifestString(
            publisherPublic, publisherSecret, pubSigningKeys1.first, pubSigningKeys1.second, 1));

        std::vector<std::string> const cfgPublisherKeys({strHex(publisherPublic)});
        std::vector<std::string> const emptyCfgKeys;

        BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublisherKeys));

        std::vector<Validator> const list = [this] {
            static constexpr auto kListSize = 20;
            std::vector<Validator> list;
            list.reserve(kListSize);
            while (list.size() < kListSize)
                list.push_back(randomValidator());
            return list;
        }();

        // Process a list
        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        NetClock::time_point const validUntil = env.timeKeeper().now() + 3600s;
        auto const blob = makeList(list, 1, validUntil.time_since_epoch().count());
        auto const sig = signList(blob, pubSigningKeys1);

        {
            // list unavailable
            auto const available = trustedKeys->getAvailable(hexPublic);
            BEAST_EXPECT(!available);
        }

        {
            // a manifest longer than the base64 of the largest manifest is
            // refused before it is decoded
            std::string const oversized(kMaxManifestBase64 + 1, 'A');
            BEAST_EXPECT(
                trustedKeys
                    ->applyLists(env.current()->rules(), oversized, 1, {{blob, sig, {}}}, siteUri)
                    .bestDisposition() == ListDisposition::Invalid);
        }

        BEAST_EXPECT(
            trustedKeys->applyLists(env.current()->rules(), manifest, 1, {{blob, sig, {}}}, siteUri)
                .bestDisposition() == ListDisposition::Accepted);

        {
            // invalid public key
            auto const available = trustedKeys->getAvailable(hexPublic + "invalid", 1);
            BEAST_EXPECT(!available);
        }

        {
            // hex of 33 bytes with a first byte that no key has
            auto const available = trustedKeys->getAvailable("04" + std::string(64, '0'), 1);
            BEAST_EXPECT(!available);
        }

        {
            // unknown public key
            auto const badSecret = randomSecretKey();
            auto const badPublic = derivePublicKey(KeyType::Ed25519, badSecret);
            auto const hexBad = strHex(badPublic.begin(), badPublic.end());

            auto const available = trustedKeys->getAvailable(hexBad, 1);
            BEAST_EXPECT(!available);
        }
        {
            // bad version 0
            auto const available = trustedKeys->getAvailable(hexPublic, 0);
            if (BEAST_EXPECT(available))
            {
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                auto const& a = *available;
                BEAST_EXPECT(!a);
            }
        }
        {
            // bad version 3
            auto const available = trustedKeys->getAvailable(hexPublic, 3);
            if (BEAST_EXPECT(available))
            {
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                auto const& a = *available;
                BEAST_EXPECT(!a);
            }
        }
        {
            // version 1
            auto const available = trustedKeys->getAvailable(hexPublic, 1);
            if (BEAST_EXPECT(available))
            {
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                auto const& a = *available;
                BEAST_EXPECT(a[jss::public_key] == hexPublic);
                BEAST_EXPECT(a[jss::manifest] == manifest);
                BEAST_EXPECT(a[jss::version] == 1);

                BEAST_EXPECT(a[jss::blob] == blob);
                BEAST_EXPECT(a[jss::signature] == sig);
                BEAST_EXPECT(!a.isMember(jss::blobs_v2));
            }
        }

        {
            // version 2
            auto const available = trustedKeys->getAvailable(hexPublic, 2);
            if (BEAST_EXPECT(available))
            {
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                auto const& a = *available;
                BEAST_EXPECT(a[jss::public_key] == hexPublic);
                BEAST_EXPECT(a[jss::manifest] == manifest);
                BEAST_EXPECT(a[jss::version] == 2);

                if (BEAST_EXPECT(a.isMember(jss::blobs_v2)))
                {
                    BEAST_EXPECT(!a.isMember(jss::blob));
                    BEAST_EXPECT(!a.isMember(jss::signature));
                    auto const& blobsV2 = a[jss::blobs_v2];
                    BEAST_EXPECT(blobsV2.isArray() && blobsV2.size() == 1);

                    BEAST_EXPECT(blobsV2[0u][jss::blob] == blob);
                    BEAST_EXPECT(blobsV2[0u][jss::signature] == sig);
                }
            }
        }

        {
            // A list entry whose key is not hex, or is hex of 33 bytes with a
            // first byte that no key has, is skipped; the other entries are
            // kept.
            std::string const data = R"({"sequence":2,"expiration":)" +
                std::to_string(validUntil.time_since_epoch().count()) +
                R"(,"validators":[{"validation_public_key":"NotHex"},)" +
                R"({"validation_public_key":"04)" + std::string(64, '0') + R"("},)" +
                R"({"validation_public_key":")" + strHex(list[0].masterPublic) +
                R"(","manifest":")" + list[0].manifest + R"("}]})";
            auto const blob2 = base64Encode(data);
            auto const sig2 = signList(blob2, pubSigningKeys1);
            BEAST_EXPECT(
                trustedKeys
                    ->applyLists(env.current()->rules(), manifest, 1, {{blob2, sig2, {}}}, siteUri)
                    .bestDisposition() == ListDisposition::Accepted);
            BEAST_EXPECT(trustedKeys->listed(list[0].masterPublic));
            BEAST_EXPECT(!trustedKeys->listed(list[1].masterPublic));
        }
    }

    void
    testUpdateTrusted()
    {
        testcase("Update trusted");

        std::string const siteUri = "testUpdateTrusted.test";

        ManifestCache manifestsOuter;
        jtx::Env env(*this);
        auto& app = env.app();
        auto trustedKeysOuter = std::make_unique<ValidatorList>(
            manifestsOuter,
            manifestsOuter,
            env.timeKeeper(),
            app.config().legacy(Sections::kDatabasePath),
            env.journal);

        std::vector<std::string> const cfgPublishersOuter;
        HashSet<NodeID> activeValidatorsOuter;

        std::size_t const maxKeys = 40;
        {
            std::vector<std::string> cfgKeys;
            cfgKeys.reserve(maxKeys);
            HashSet<NodeID> unseenValidators;

            while (cfgKeys.size() != maxKeys)
            {
                auto const valKey = randomNode();
                cfgKeys.push_back(toBase58(TokenType::NodePublic, valKey));
                if (cfgKeys.size() <= maxKeys - 5)
                {
                    activeValidatorsOuter.emplace(calcNodeID(valKey));
                }
                else
                {
                    unseenValidators.emplace(calcNodeID(valKey));
                }
            }

            BEAST_EXPECT(trustedKeysOuter->load({}, cfgKeys, cfgPublishersOuter));

            // updateTrusted should make all configured validators trusted
            // even if they are not active/seen
            TrustChanges changes = trustedKeysOuter->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            for (auto const& val : unseenValidators)
                activeValidatorsOuter.emplace(val);

            BEAST_EXPECT(changes.added == activeValidatorsOuter);
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(trustedKeysOuter->quorum() == std::ceil(cfgKeys.size() * 0.8f));
            for (auto const& val : cfgKeys)
            {
                if (auto const valKey = parseBase58<PublicKey>(TokenType::NodePublic, val))
                {
                    BEAST_EXPECT(trustedKeysOuter->listed(*valKey));
                    BEAST_EXPECT(trustedKeysOuter->trusted(*valKey));
                }
                else
                {
                    fail();
                }
            }

            changes = trustedKeysOuter->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(trustedKeysOuter->quorum() == std::ceil(cfgKeys.size() * 0.8f));
        }
        {
            // update with manifests
            auto const masterPrivate = randomSecretKey();
            auto const masterPublic = derivePublicKey(KeyType::Ed25519, masterPrivate);

            std::vector<std::string> const cfgKeys({toBase58(TokenType::NodePublic, masterPublic)});

            BEAST_EXPECT(trustedKeysOuter->load({}, cfgKeys, cfgPublishersOuter));

            auto const signingKeys1 = randomKeyPair(KeyType::Secp256k1);
            auto const signingPublic1 = signingKeys1.first;
            activeValidatorsOuter.emplace(calcNodeID(masterPublic));

            // Should not trust ephemeral signing key if there is no manifest
            TrustChanges changes = trustedKeysOuter->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.added == asNodeIDs({masterPublic}));
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(trustedKeysOuter->quorum() == std::ceil((maxKeys + 1) * 0.8f));
            BEAST_EXPECT(trustedKeysOuter->listed(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->trusted(masterPublic));
            BEAST_EXPECT(!trustedKeysOuter->listed(signingPublic1));
            BEAST_EXPECT(!trustedKeysOuter->trusted(signingPublic1));

            // Should trust the ephemeral signing key from the applied manifest
            auto m1 = deserializeManifest(makeManifestString(
                masterPublic, masterPrivate, signingPublic1, signingKeys1.second, 1));

            BEAST_EXPECT(
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                manifestsOuter.applyManifest(std::move(*m1), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(trustedKeysOuter->listed(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->trusted(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->listed(signingPublic1));
            BEAST_EXPECT(trustedKeysOuter->trusted(signingPublic1));

            // Should only trust the ephemeral signing key
            // from the newest applied manifest
            auto const signingKeys2 = randomKeyPair(KeyType::Secp256k1);
            auto const signingPublic2 = signingKeys2.first;
            auto m2 = deserializeManifest(makeManifestString(
                masterPublic, masterPrivate, signingPublic2, signingKeys2.second, 2));
            BEAST_EXPECT(
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                manifestsOuter.applyManifest(std::move(*m2), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            BEAST_EXPECT(trustedKeysOuter->listed(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->trusted(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->listed(signingPublic2));
            BEAST_EXPECT(trustedKeysOuter->trusted(signingPublic2));
            BEAST_EXPECT(!trustedKeysOuter->listed(signingPublic1));
            BEAST_EXPECT(!trustedKeysOuter->trusted(signingPublic1));

            // Should not trust keys from revoked master public key
            auto const signingKeysMax = randomKeyPair(KeyType::Secp256k1);
            auto const signingPublicMax = signingKeysMax.first;
            activeValidatorsOuter.emplace(calcNodeID(signingPublicMax));
            auto max = deserializeManifest(makeRevocationString(masterPublic, masterPrivate));

            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            BEAST_EXPECT(max->revoked());
            BEAST_EXPECT(
                manifestsOuter.applyManifest(std::move(*max), ManifestRateLimitCapPolicy::Capped) ==
                ManifestDisposition::Accepted);
            // NOLINTEND(bugprone-unchecked-optional-access)

            BEAST_EXPECT(manifestsOuter.getSigningKey(masterPublic) == masterPublic);
            BEAST_EXPECT(manifestsOuter.revoked(masterPublic));

            // Revoked key remains trusted until list is updated
            BEAST_EXPECT(trustedKeysOuter->listed(masterPublic));
            BEAST_EXPECT(trustedKeysOuter->trusted(masterPublic));

            changes = trustedKeysOuter->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed == asNodeIDs({masterPublic}));
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(trustedKeysOuter->quorum() == std::ceil(maxKeys * 0.8f));
            BEAST_EXPECT(trustedKeysOuter->listed(masterPublic));
            BEAST_EXPECT(!trustedKeysOuter->trusted(masterPublic));
            BEAST_EXPECT(!trustedKeysOuter->listed(signingPublicMax));
            BEAST_EXPECT(!trustedKeysOuter->trusted(signingPublicMax));
            BEAST_EXPECT(!trustedKeysOuter->listed(signingPublic2));
            BEAST_EXPECT(!trustedKeysOuter->trusted(signingPublic2));
            BEAST_EXPECT(!trustedKeysOuter->listed(signingPublic1));
            BEAST_EXPECT(!trustedKeysOuter->trusted(signingPublic1));
        }
        {
            // Make quorum unattainable if lists from any publishers are
            // unavailable
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifestsOuter,
                manifestsOuter,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);
            auto const publisherSecret = randomSecretKey();
            auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);

            std::vector<std::string> const cfgPublishers({strHex(publisherPublic)});
            std::vector<std::string> const emptyCfgKeys;

            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers));

            TrustChanges const changes = trustedKeys->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(trustedKeys->quorum() == std::numeric_limits<std::size_t>::max());
        }
        {
            // Trust explicitly listed validators also when list threshold is
            // higher than 1
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifestsOuter,
                manifestsOuter,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);
            auto const masterPrivate = randomSecretKey();
            auto const masterPublic = derivePublicKey(KeyType::Ed25519, masterPrivate);
            std::vector<std::string> const cfgKeys({toBase58(TokenType::NodePublic, masterPublic)});

            auto const publisher1Secret = randomSecretKey();
            auto const publisher1Public = derivePublicKey(KeyType::Ed25519, publisher1Secret);
            auto const publisher2Secret = randomSecretKey();
            auto const publisher2Public = derivePublicKey(KeyType::Ed25519, publisher2Secret);
            std::vector<std::string> const cfgPublishers(
                {strHex(publisher1Public), strHex(publisher2Public)});

            BEAST_EXPECT(trustedKeys->load({}, cfgKeys, cfgPublishers, std::size_t(2)));

            TrustChanges const changes = trustedKeys->updateTrusted(
                activeValidatorsOuter,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(changes.added.size() == 1);
            BEAST_EXPECT(trustedKeys->listed(masterPublic));
            BEAST_EXPECT(trustedKeys->trusted(masterPublic));
        }
        {
            // Should use custom minimum quorum
            std::size_t const minQuorum = 1;
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal,
                minQuorum);

            std::size_t const n = 10;
            std::vector<std::string> cfgKeys;
            cfgKeys.reserve(n);
            HashSet<NodeID> expectedTrusted;
            HashSet<NodeID> activeValidators;
            NodeID toBeSeen;

            while (cfgKeys.size() < n)
            {
                auto const valKey = randomNode();
                cfgKeys.push_back(toBase58(TokenType::NodePublic, valKey));
                expectedTrusted.emplace(calcNodeID(valKey));
                if (cfgKeys.size() < std::ceil(n * 0.8f))
                {
                    activeValidators.emplace(calcNodeID(valKey));
                }
                else if (cfgKeys.size() < std::ceil(n * 0.8f))
                {
                    toBeSeen = calcNodeID(valKey);
                }
            }

            BEAST_EXPECT(trustedKeys->load({}, cfgKeys, cfgPublishersOuter));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(changes.added == expectedTrusted);
            BEAST_EXPECT(trustedKeys->quorum() == minQuorum);

            // Use configured quorum even when seen validators >= quorum
            activeValidators.emplace(toBeSeen);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(trustedKeys->quorum() == minQuorum);
        }
        {
            // Remove expired published list
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifestsOuter,
                manifestsOuter,
                env.app().getTimeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            std::vector<std::string> const emptyCfgKeys;
            auto const publisherKeys = randomKeyPair(KeyType::Secp256k1);
            auto const pubSigningKeys = randomKeyPair(KeyType::Secp256k1);
            auto const manifest = base64Encode(makeManifestString(
                publisherKeys.first,
                publisherKeys.second,
                pubSigningKeys.first,
                pubSigningKeys.second,
                1));

            std::vector<std::string> const cfgPublisherKeys({strHex(publisherKeys.first)});

            BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublisherKeys));

            std::vector<Validator> list({randomValidator(), randomValidator()});
            HashSet<NodeID> activeValidators(
                asNodeIDs({list[0].masterPublic, list[1].masterPublic}));

            // do not apply expired list
            auto const version = 1;
            auto const sequence = 1;
            using namespace std::chrono_literals;
            NetClock::time_point const validUntil = env.timeKeeper().now() + 60s;
            auto const blob = makeList(list, sequence, validUntil.time_since_epoch().count());
            auto const sig = signList(blob, pubSigningKeys);

            BEAST_EXPECT(
                ListDisposition::Accepted ==
                trustedKeys
                    ->applyLists(
                        env.current()->rules(), manifest, version, {{blob, sig, {}}}, siteUri)
                    .bestDisposition());

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(changes.added == activeValidators);
            for (Validator const& val : list)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.signingPublic));
            }
            BEAST_EXPECT(trustedKeys->quorum() == 2);

            env.timeKeeper().set(validUntil);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed == activeValidators);
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(!trustedKeys->trusted(list[0].masterPublic));
            BEAST_EXPECT(!trustedKeys->trusted(list[1].masterPublic));
            BEAST_EXPECT(trustedKeys->quorum() == std::numeric_limits<std::size_t>::max());

            // (Re)trust validators from new valid list
            std::vector<Validator> list2({list[0], randomValidator()});
            activeValidators.insert(calcNodeID(list2[1].masterPublic));
            auto const sequence2 = 2;
            NetClock::time_point const expiration2 = env.timeKeeper().now() + 60s;
            auto const blob2 = makeList(list2, sequence2, expiration2.time_since_epoch().count());
            auto const sig2 = signList(blob2, pubSigningKeys);

            BEAST_EXPECT(
                ListDisposition::Accepted ==
                trustedKeys
                    ->applyLists(
                        env.current()->rules(), manifest, version, {{blob2, sig2, {}}}, siteUri)
                    .bestDisposition());

            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(changes.removed.empty());
            BEAST_EXPECT(
                changes.added == asNodeIDs({list2[0].masterPublic, list2[1].masterPublic}));
            for (Validator const& val : list2)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.signingPublic));
            }
            BEAST_EXPECT(!trustedKeys->trusted(list[1].masterPublic));
            BEAST_EXPECT(!trustedKeys->trusted(list[1].signingPublic));
            BEAST_EXPECT(trustedKeys->quorum() == 2);
        }
        {
            // Test 1-9 configured validators
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifestsOuter,
                manifestsOuter,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            std::vector<std::string> const cfgPublishers;
            HashSet<NodeID> activeValidators;
            HashSet<PublicKey> activeKeys;

            std::vector<std::string> cfgKeys;
            cfgKeys.reserve(9);

            while (cfgKeys.size() < cfgKeys.capacity())
            {
                auto const valKey = randomNode();
                cfgKeys.push_back(toBase58(TokenType::NodePublic, valKey));
                activeValidators.emplace(calcNodeID(valKey));
                activeKeys.emplace(valKey);
                BEAST_EXPECT(trustedKeys->load({}, cfgKeys, cfgPublishers));
                TrustChanges const changes = trustedKeys->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(changes.removed.empty());
                BEAST_EXPECT(changes.added == asNodeIDs({valKey}));
                BEAST_EXPECT(trustedKeys->quorum() == std::ceil(cfgKeys.size() * 0.8f));
                for (auto const& key : activeKeys)
                    BEAST_EXPECT(trustedKeys->trusted(key));
            }
        }
        {
            // Test 2-9 configured validators as validator
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifestsOuter,
                manifestsOuter,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            auto const localKey = randomNode();
            std::vector<std::string> const cfgPublishers;
            HashSet<NodeID> activeValidators;
            HashSet<PublicKey> activeKeys;
            std::vector<std::string> cfgKeys{toBase58(TokenType::NodePublic, localKey)};
            cfgKeys.reserve(9);

            while (cfgKeys.size() < cfgKeys.capacity())
            {
                auto const valKey = randomNode();
                cfgKeys.push_back(toBase58(TokenType::NodePublic, valKey));
                activeValidators.emplace(calcNodeID(valKey));
                activeKeys.emplace(valKey);

                BEAST_EXPECT(trustedKeys->load(localKey, cfgKeys, cfgPublishers));
                TrustChanges const changes = trustedKeys->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(changes.removed.empty());
                if (cfgKeys.size() > 2)
                {
                    BEAST_EXPECT(changes.added == asNodeIDs({valKey}));
                }
                else
                {
                    BEAST_EXPECT(changes.added == asNodeIDs({localKey, valKey}));
                }

                BEAST_EXPECT(trustedKeys->quorum() == std::ceil(cfgKeys.size() * 0.8f));

                for (auto const& key : activeKeys)
                    BEAST_EXPECT(trustedKeys->trusted(key));
            }
        }
        {
            // Trusted set should include all validators from multiple lists
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            HashSet<NodeID> activeValidators;
            std::vector<Validator> valKeys;
            valKeys.reserve(maxKeys);

            while (valKeys.size() != maxKeys)
            {
                valKeys.push_back(randomValidator());
                activeValidators.emplace(calcNodeID(valKeys.back().masterPublic));
            }

            // locals[0]: from 0 to maxKeys - 4
            // locals[1]: from 1 to maxKeys - 2
            // locals[2]: from 2 to maxKeys
            static constexpr int kPublishers = 3;
            std::array<
                std::pair<decltype(valKeys)::const_iterator, decltype(valKeys)::const_iterator>,
                kPublishers>
                locals = {
                    std::make_pair(valKeys.cbegin(), valKeys.cend() - 4),
                    std::make_pair(valKeys.cbegin() + 1, valKeys.cend() - 2),
                    std::make_pair(valKeys.cbegin() + 2, valKeys.cend()),
            };

            auto const addPublishedList = [&, this](int i) {
                auto const publisherSecret = randomSecretKey();
                auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
                auto const pubSigningKeys = randomKeyPair(KeyType::Secp256k1);
                auto const manifest = base64Encode(makeManifestString(
                    publisherPublic,
                    publisherSecret,
                    pubSigningKeys.first,
                    pubSigningKeys.second,
                    1));

                std::vector<std::string> const cfgPublishers({strHex(publisherPublic)});
                std::vector<std::string> const emptyCfgKeys;

                // Threshold of 1 will result in a union of all the lists
                BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers, std::size_t(1)));

                auto const version = 1;
                auto const sequence = 1;
                using namespace std::chrono_literals;
                NetClock::time_point const validUntil = env.timeKeeper().now() + 3600s;
                std::vector<Validator> const localKeys{locals[i].first, locals[i].second};
                auto const blob =
                    makeList(localKeys, sequence, validUntil.time_since_epoch().count());
                auto const sig = signList(blob, pubSigningKeys);

                BEAST_EXPECT(
                    ListDisposition::Accepted ==
                    trustedKeys
                        ->applyLists(
                            env.current()->rules(), manifest, version, {{blob, sig, {}}}, siteUri)
                        .bestDisposition());
            };

            // Apply multiple published lists
            for (auto i = 0; i < kPublishers; ++i)
                addPublishedList(i);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);

            TrustChanges const changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(valKeys.size() * 0.8f));

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());
        }
        {
            // Trusted set should include validators from intersection of lists
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            HashSet<NodeID> activeValidators;
            std::vector<Validator> valKeys;
            valKeys.reserve(maxKeys);

            while (valKeys.size() != maxKeys)
            {
                valKeys.push_back(randomValidator());
                activeValidators.emplace(calcNodeID(valKeys.back().masterPublic));
            }

            // locals[0]: from 0 to maxKeys - 4
            // locals[1]: from 1 to maxKeys - 2
            // locals[2]: from 2 to maxKeys
            // intersection of at least 2: same as locals[1]
            // intersection when 1 is dropped: from 2 to maxKeys - 4
            static constexpr int kPublishers = 3;
            std::array<
                std::pair<decltype(valKeys)::const_iterator, decltype(valKeys)::const_iterator>,
                kPublishers>
                locals = {
                    std::make_pair(valKeys.cbegin(), valKeys.cend() - 4),
                    std::make_pair(valKeys.cbegin() + 1, valKeys.cend() - 2),
                    std::make_pair(valKeys.cbegin() + 2, valKeys.cend()),
            };

            auto const addPublishedList = [&, this](
                                              int i,
                                              NetClock::time_point& validUntil1,
                                              NetClock::time_point& validUntil2) {
                auto const publisherSecret = randomSecretKey();
                auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
                auto const pubSigningKeys = randomKeyPair(KeyType::Secp256k1);
                auto const manifest = base64Encode(makeManifestString(
                    publisherPublic,
                    publisherSecret,
                    pubSigningKeys.first,
                    pubSigningKeys.second,
                    1));

                std::vector<std::string> const cfgPublishers({strHex(publisherPublic)});
                std::vector<std::string> const emptyCfgKeys;

                BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers));

                auto const version = 1;
                auto const sequence = 1;
                using namespace std::chrono_literals;
                // Want to drop 1 sooner
                std::chrono::seconds duration;
                if (i == 2)
                {
                    duration = 120s;
                }
                else if (i == 1)
                {
                    duration = 60s;
                }
                else
                {
                    duration = 3600s;
                }
                NetClock::time_point const validUntil = env.timeKeeper().now() + duration;
                if (i == 1)
                {
                    validUntil1 = validUntil;
                }
                else if (i == 2)
                {
                    validUntil2 = validUntil;
                }
                std::vector<Validator> const localKeys{locals[i].first, locals[i].second};
                auto const blob =
                    makeList(localKeys, sequence, validUntil.time_since_epoch().count());
                auto const sig = signList(blob, pubSigningKeys);

                BEAST_EXPECT(
                    ListDisposition::Accepted ==
                    trustedKeys
                        ->applyLists(
                            env.current()->rules(), manifest, version, {{blob, sig, {}}}, siteUri)
                        .bestDisposition());
            };

            // Apply multiple published lists
            // validUntil1 is expiration time for locals[1]
            NetClock::time_point validUntil1, validUntil2;
            for (auto i = 0; i < kPublishers; ++i)
                addPublishedList(i, validUntil1, validUntil2);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            BEAST_EXPECT(trustedKeys->quorum() == std::ceil((valKeys.size() - 3) * 0.8f));

            for (auto const& val : valKeys)
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));

            HashSet<NodeID> added;
            for (std::size_t i = 0; i < maxKeys; ++i)
            {
                auto const& val = valKeys[i];
                if (i >= 1 && i < maxKeys - 2)
                {
                    BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                    added.insert(calcNodeID(val.masterPublic));
                }
                else
                {
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire locals[1]
            env.timeKeeper().set(validUntil1);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            BEAST_EXPECT(trustedKeys->quorum() == std::ceil((valKeys.size() - 6) * 0.8f));

            for (auto const& val : valKeys)
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));

            HashSet<NodeID> removed;
            for (std::size_t i = 0; i < maxKeys; ++i)
            {
                auto const& val = valKeys[i];
                if (i >= 2 && i < maxKeys - 4)
                {
                    BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                }
                else
                {
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    if (i >= 1 && i < maxKeys - 2)
                        removed.insert(calcNodeID(val.masterPublic));
                }
            }

            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);

            // Expire locals[2], which removes all validators
            env.timeKeeper().set(validUntil2);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            BEAST_EXPECT(trustedKeys->quorum() == std::numeric_limits<std::size_t>::max());

            removed.clear();
            for (std::size_t i = 0; i < maxKeys; ++i)
            {
                auto const& val = valKeys[i];
                if (i < maxKeys - 4)
                {
                    BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                }
                else
                {
                    BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                }

                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                if (i >= 2 && i < maxKeys - 4)
                    removed.insert(calcNodeID(val.masterPublic));
            }

            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
    }

    void
    testExpires()
    {
        testcase("Expires");

        std::string const siteUri = "testExpires.test";

        jtx::Env env(*this);
        auto& app = env.app();

        auto const toStr = [](PublicKey const& publicKey) {
            return toBase58(TokenType::NodePublic, publicKey);
        };

        // Config listed keys
        {
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            // Empty list has no expiration
            BEAST_EXPECT(trustedKeys->expires() == std::nullopt);

            // Config listed keys have maximum expiry
            PublicKey const localCfgListed = randomNode();
            trustedKeys->load({}, {toStr(localCfgListed)}, {});
            BEAST_EXPECT(
                trustedKeys->expires() &&
                trustedKeys->expires().value() == NetClock::time_point::max());
            BEAST_EXPECT(trustedKeys->listed(localCfgListed));
        }

        // Published keys with expirations
        {
            ManifestCache manifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            std::vector<Validator> validators = {randomValidator()};
            HashSet<NodeID> activeValidators;
            for (Validator const& val : validators)
                activeValidators.insert(calcNodeID(val.masterPublic));
            // Store prepared list data to control when it is applied
            struct PreparedList
            {
                PublicKey publisherPublic;
                std::string manifest;
                std::vector<ValidatorBlobInfo> blobs;
                int version;
                std::vector<NetClock::time_point> expirations;
            };

            using namespace std::chrono_literals;
            auto const addPublishedList = [this, &env, &trustedKeys, &validators] {
                auto const publisherSecret = randomSecretKey();
                auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
                auto const pubSigningKeys = randomKeyPair(KeyType::Secp256k1);
                auto const manifest = base64Encode(makeManifestString(
                    publisherPublic,
                    publisherSecret,
                    pubSigningKeys.first,
                    pubSigningKeys.second,
                    1));

                std::vector<std::string> const cfgPublishers({strHex(publisherPublic)});
                std::vector<std::string> const emptyCfgKeys;

                BEAST_EXPECT(trustedKeys->load({}, emptyCfgKeys, cfgPublishers));

                auto const version = 2;
                auto const sequence1 = 1;
                NetClock::time_point const expiration1 = env.timeKeeper().now() + 1800s;
                auto const blob1 =
                    makeList(validators, sequence1, expiration1.time_since_epoch().count());
                auto const sig1 = signList(blob1, pubSigningKeys);

                NetClock::time_point const effective2 = expiration1 - 300s;
                NetClock::time_point const expiration2 = effective2 + 1800s;
                auto const sequence2 = 2;
                auto const blob2 = makeList(
                    validators,
                    sequence2,
                    expiration2.time_since_epoch().count(),
                    effective2.time_since_epoch().count());
                auto const sig2 = signList(blob2, pubSigningKeys);

                return PreparedList{
                    .publisherPublic = publisherPublic,
                    .manifest = manifest,
                    .blobs =
                        {
                            {.blob = blob1, .signature = sig1, .manifest = {}},
                            {.blob = blob2, .signature = sig2, .manifest = {}},
                        },
                    .version = version,
                    .expirations = {expiration1, expiration2},
                };
            };

            // Configure two publishers and prepare 2 lists
            PreparedList prep1 = addPublishedList();
            env.timeKeeper().set(env.timeKeeper().now() + 200s);
            PreparedList const prep2 = addPublishedList();

            // Initially, no list has been published, so no known expiration
            BEAST_EXPECT(trustedKeys->expires() == std::nullopt);

            // Apply first list
            checkResult(
                trustedKeys->applyLists(
                    env.current()->rules(), prep1.manifest, prep1.version, prep1.blobs, siteUri),
                prep1.publisherPublic,
                ListDisposition::Pending,
                ListDisposition::Accepted);

            // One list still hasn't published, so expiration is still
            // unknown
            BEAST_EXPECT(trustedKeys->expires() == std::nullopt);

            // Apply second list
            checkResult(
                trustedKeys->applyLists(
                    env.current()->rules(), prep2.manifest, prep2.version, prep2.blobs, siteUri),
                prep2.publisherPublic,
                ListDisposition::Pending,
                ListDisposition::Accepted);
            // We now have loaded both lists, so expiration is known
            BEAST_EXPECT(
                trustedKeys->expires() &&
                trustedKeys->expires().value() == prep1.expirations.back());

            // Advance past the first list's LAST validFrom date. It remains
            // the earliest validUntil, while rotating in the second list
            {
                env.timeKeeper().set(prep1.expirations.front() - 1s);
                auto const changes = trustedKeys->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(
                    trustedKeys->expires() &&
                    trustedKeys->expires().value() == prep1.expirations.back());
                BEAST_EXPECT(!changes.added.empty());
                BEAST_EXPECT(changes.removed.empty());
            }

            // Advance past the first list's LAST validUntil, but it remains
            // the earliest validUntil, while being invalidated
            {
                env.timeKeeper().set(prep1.expirations.back() + 1s);
                auto const changes = trustedKeys->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(
                    trustedKeys->expires() &&
                    trustedKeys->expires().value() == prep1.expirations.back());
                BEAST_EXPECT(changes.added.empty());
                BEAST_EXPECT(changes.removed.empty());
            }
        }
    }

    void
    testNegativeUNL()
    {
        testcase("NegativeUNL");
        jtx::Env env(*this);
        ManifestCache manifests;

        auto const createValidatorList =
            [&](std::uint32_t vlSize,
                std::optional<std::size_t> minimumQuorum = {}) -> std::shared_ptr<ValidatorList> {
            auto trustedKeys = std::make_shared<ValidatorList>(
                manifests,
                manifests,
                env.timeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal,
                minimumQuorum);

            std::vector<std::string> const cfgPublishers;
            std::vector<std::string> cfgKeys;
            HashSet<NodeID> activeValidators;
            cfgKeys.reserve(vlSize);
            while (cfgKeys.size() < cfgKeys.capacity())
            {
                auto const valKey = randomNode();
                cfgKeys.push_back(toBase58(TokenType::NodePublic, valKey));
                activeValidators.emplace(calcNodeID(valKey));
            }
            if (trustedKeys->load({}, cfgKeys, cfgPublishers))
            {
                trustedKeys->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                if (minimumQuorum == trustedKeys->quorum() ||
                    trustedKeys->quorum() == std::ceil(cfgKeys.size() * 0.8f))
                    return trustedKeys;
            }
            return nullptr;
        };

        /*
         * Test NegativeUNL
         * == Combinations ==
         * -- UNL size: 34, 35, 57
         * -- nUNL size: 0%, 20%, 30%, 50%
         *
         * == with UNL size 60
         * -- set == get,
         * -- check quorum, with nUNL size: 0, 12, 30, 18
         * -- nUNL overlap: |nUNL - UNL| = 5, with nUNL size: 18
         * -- with command line minimumQuorum = 50%,
         *    seen_reliable affected by nUNL
         */

        {
            HashSet<NodeID> const activeValidators;
            //== Combinations ==
            std::array<std::uint32_t, 4> const unlSizes = {34, 35, 39, 60};
            std::array<std::uint32_t, 4> const nUnlPercent = {0, 20, 30, 50};
            for (auto const us : unlSizes)
            {
                for (auto const np : nUnlPercent)
                {
                    auto const validators = createValidatorList(us);
                    BEAST_EXPECT(validators);
                    if (validators)
                    {
                        std::uint32_t const nUnlSize = us * np / 100;
                        auto unl = validators->getTrustedMasterKeys();
                        HashSet<PublicKey> nUnl;
                        auto it = unl.begin();
                        for (std::uint32_t i = 0; i < nUnlSize; ++i)
                        {
                            nUnl.insert(*it);
                            ++it;
                        }
                        validators->setNegativeUNL(nUnl);
                        validators->updateTrusted(
                            activeValidators,
                            env.timeKeeper().now(),
                            env.app().getOPs(),
                            env.app().getOverlay(),
                            env.app().getHashRouter());
                        BEAST_EXPECT(
                            validators->quorum() ==
                            static_cast<std::size_t>(
                                std::ceil(std::max((us - nUnlSize) * 0.8f, us * 0.6f))));
                    }
                }
            }
        }

        {
            //== with UNL size 60
            auto validators = createValidatorList(60);
            BEAST_EXPECT(validators);
            if (validators)
            {
                HashSet<NodeID> activeValidators;
                auto unl = validators->getTrustedMasterKeys();
                BEAST_EXPECT(unl.size() == 60);
                {
                    //-- set == get,
                    //-- check quorum, with nUNL size: 0, 30, 18, 12
                    auto const nUnlChange = [&](std::uint32_t nUnlSize,
                                                std::uint32_t quorum) -> bool {
                        HashSet<PublicKey> nUnl;
                        auto it = unl.begin();
                        for (std::uint32_t i = 0; i < nUnlSize; ++i)
                        {
                            nUnl.insert(*it);
                            ++it;
                        }
                        validators->setNegativeUNL(nUnl);
                        auto const nUnlTemp = validators->getNegativeUNL();
                        if (nUnlTemp.size() == nUnl.size())
                        {
                            for (auto& n : nUnlTemp)
                            {
                                if (!nUnl.contains(n))
                                    return false;
                            }
                            validators->updateTrusted(
                                activeValidators,
                                env.timeKeeper().now(),
                                env.app().getOPs(),
                                env.app().getOverlay(),
                                env.app().getHashRouter());
                            return validators->quorum() == quorum;
                        }
                        return false;
                    };
                    BEAST_EXPECT(nUnlChange(0, 48));
                    BEAST_EXPECT(nUnlChange(30, 36));
                    BEAST_EXPECT(nUnlChange(18, 36));
                    BEAST_EXPECT(nUnlChange(12, 39));
                }

                {
                    // nUNL overlap: |nUNL - UNL| = 5, with nUNL size:
                    // 18
                    auto nUnl = validators->getNegativeUNL();
                    BEAST_EXPECT(nUnl.size() == 12);
                    std::size_t const ss = 33;
                    std::vector<uint8_t> data(ss, 0);
                    data[0] = 0xED;
                    for (int i = 0; i < 6; ++i)
                    {
                        Slice const s(data.data(), ss);
                        data[1]++;
                        nUnl.emplace(s);
                    }
                    validators->setNegativeUNL(nUnl);
                    validators->updateTrusted(
                        activeValidators,
                        env.timeKeeper().now(),
                        env.app().getOPs(),
                        env.app().getOverlay(),
                        env.app().getHashRouter());
                    BEAST_EXPECT(validators->quorum() == 39);
                }
            }
        }

        {
            //== with UNL size 60
            //-- with command line minimumQuorum = 50%,
            //   seen_reliable affected by nUNL
            auto const validators = createValidatorList(60, 30);
            BEAST_EXPECT(validators);
            if (validators)
            {
                HashSet<NodeID> activeValidators;
                HashSet<PublicKey> unl = validators->getTrustedMasterKeys();
                auto it = unl.begin();
                for (std::uint32_t i = 0; i < 50; ++i)
                {
                    activeValidators.insert(calcNodeID(*it));
                    ++it;
                }
                validators->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(validators->quorum() == 30);
                HashSet<PublicKey> nUnl;
                it = unl.begin();
                for (std::uint32_t i = 0; i < 20; ++i)
                {
                    nUnl.insert(*it);
                    ++it;
                }
                validators->setNegativeUNL(nUnl);
                validators->updateTrusted(
                    activeValidators,
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter());
                BEAST_EXPECT(validators->quorum() == 30);
            }
        }
    }

    void
    testSha512Hash()
    {
        testcase("Sha512 hashing");
        // Tests that ValidatorList hash_append helpers with a single blob
        // return the same result as xrpl::Sha512Half
        std::string const manifest = "This is not really a manifest";
        std::string const blob = "This is not really a blob";
        std::string const signature = "This is not really a signature";
        std::uint32_t const version = 1;

        auto const global = sha512Half(manifest, blob, signature, version);
        BEAST_EXPECT(!!global);

        std::vector<ValidatorBlobInfo> blobVector(1);
        blobVector[0].blob = blob;
        blobVector[0].signature = signature;
        BEAST_EXPECT(global == sha512Half(manifest, blobVector, version));
        BEAST_EXPECT(global != sha512Half(signature, blobVector, version));

        {
            std::map<std::size_t, ValidatorBlobInfo> const blobMap{{99, blobVector[0]}};
            BEAST_EXPECT(global == sha512Half(manifest, blobMap, version));
            BEAST_EXPECT(global != sha512Half(blob, blobMap, version));
        }

        {
            protocol::TMValidatorListCollection msg2;
            msg2.set_manifest(manifest);
            msg2.set_version(version);
            auto& bi = *msg2.add_blobs();
            bi.set_blob(blob);
            bi.set_signature(signature);
            BEAST_EXPECT(global == sha512Half(msg2));
            bi.set_manifest(manifest);
            BEAST_EXPECT(global != sha512Half(msg2));
        }
    }

    void
    testBuildMessages()
    {
        testcase("Build and split messages");

        std::uint32_t const manifestCutoff = 7;
        auto extractHeader = [this](Message& message) {
            auto const& buffer = message.getBuffer(compression::Compressed::Off);

            boost::beast::multi_buffer buffers;

            // simulate multi-buffer
            auto const start = buffer.begin();
            auto const end = buffer.end();
            std::vector<std::uint8_t> slice(start, end);
            buffers.commit(
                boost::asio::buffer_copy(
                    buffers.prepare(slice.size()), boost::asio::buffer(slice)));

            boost::system::error_code ec;
            auto const header = detail::parseMessageHeader(ec, buffers.data(), buffers.size());
            BEAST_EXPECT(!ec);
            return std::make_pair(header, buffers);
        };
        auto extractProtocolMessage = [this, &extractHeader](Message& message) {
            auto [header, buffers] = extractHeader(message);
            if (BEAST_EXPECT(header) &&
                BEAST_EXPECT(header->messageType == protocol::mtVALIDATOR_LIST_COLLECTION))
            {
                auto const msg = detail::parseMessageContent<protocol::TMValidatorListCollection>(
                    *header, buffers.data());
                BEAST_EXPECT(msg);
                return msg;
            }
            return std::shared_ptr<protocol::TMValidatorListCollection>();
        };
        auto const verifyMessage = [this, manifestCutoff, &extractProtocolMessage](
                                       auto const version,
                                       auto const& manifest,
                                       auto const& blobInfos,
                                       auto const& messages,
                                       std::vector<std::vector<std::uint32_t>> expectedInfo) {
            BEAST_EXPECT(messages.size() == expectedInfo.size());
            auto msgIter = expectedInfo.begin();
            for (auto const& messageWithHash : messages)
            {
                if (!BEAST_EXPECT(msgIter != expectedInfo.end()))
                    break;
                if (!BEAST_EXPECT(messageWithHash.message))
                    continue;
                auto const& expectedSeqs = *msgIter;
                auto seqIter = expectedSeqs.begin();
                {
                    std::vector<ValidatorBlobInfo> hashingBlobs;
                    hashingBlobs.reserve(expectedSeqs.size());

                    auto const msg = extractProtocolMessage(*messageWithHash.message);
                    if (BEAST_EXPECT(msg))
                    {
                        BEAST_EXPECT(msg->version() == version);
                        BEAST_EXPECT(msg->manifest() == manifest);
                        for (auto const& blobInfo : msg->blobs())
                        {
                            if (!BEAST_EXPECT(seqIter != expectedSeqs.end()))
                                break;
                            auto const& expectedBlob = blobInfos.at(*seqIter);
                            hashingBlobs.push_back(expectedBlob);
                            BEAST_EXPECT(blobInfo.has_manifest() == !!expectedBlob.manifest);
                            BEAST_EXPECT(blobInfo.has_manifest() == (*seqIter < manifestCutoff));

                            if (*seqIter < manifestCutoff)
                                BEAST_EXPECT(blobInfo.manifest() == *expectedBlob.manifest);
                            BEAST_EXPECT(blobInfo.blob() == expectedBlob.blob);
                            BEAST_EXPECT(blobInfo.signature() == expectedBlob.signature);
                            ++seqIter;
                        }
                        BEAST_EXPECT(seqIter == expectedSeqs.end());
                    }
                    BEAST_EXPECT(
                        messageWithHash.hash == sha512Half(manifest, hashingBlobs, version));
                }
                ++msgIter;
            }
            BEAST_EXPECT(msgIter == expectedInfo.end());
        };
        auto const verifyBuildMessages = [this](
                                             std::pair<std::size_t, std::size_t> const& result,
                                             std::size_t expectedSequence,
                                             std::size_t expectedSize) {
            BEAST_EXPECT(result.first == expectedSequence);
            BEAST_EXPECT(result.second == expectedSize);
        };

        std::string const manifest = "This is not a manifest";
        std::uint32_t const version = 2;
        // Mutable so items can be removed in later tests.
        auto const blobInfos = [manifestCutoff = manifestCutoff] {
            std::map<std::size_t, ValidatorBlobInfo> bis;

            for (auto seq : {5, 6, 7, 10, 12})
            {
                auto& b = bis[seq];
                std::stringstream s;
                s << "This is not a blob with sequence " << seq;
                b.blob = s.str();
                s.str(std::string());
                s << "This is not a signature for sequence " << seq;
                b.signature = s.str();
                if (seq < manifestCutoff)
                {
                    // add a manifest for the "early" blobs
                    s.str(std::string());
                    s << "This is not manifest " << seq;
                    b.manifest = s.str();
                }
            }
            return bis;
        }();
        auto const maxSequence = blobInfos.rbegin()->first;
        BEAST_EXPECT(maxSequence == 12);

        std::vector<ValidatorList::MessageWithHash> messages;

        // This peer has a VL ahead of us.
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                maxSequence * 2, maxSequence, version, manifest, blobInfos, messages),
            0,
            0);
        BEAST_EXPECT(messages.empty());

        // Don't repeat the work if messages is populated, even though the
        // peerSequence provided indicates it should. Note that this
        // situation is contrived for this test and should never happen in
        // real code.
        messages.emplace_back();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                3, maxSequence, version, manifest, blobInfos, messages),
            maxSequence,
            0);
        BEAST_EXPECT(messages.size() == 1 && !messages.front().message);

        // Generate a message. Don't send the current
        messages.clear();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                5, maxSequence, version, manifest, blobInfos, messages),
            maxSequence,
            4);
        verifyMessage(version, manifest, blobInfos, messages, {{6, 7, 10, 12}});

        // Test message splitting on size limits.

        // Set a limit that should give two messages
        messages.clear();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                5, maxSequence, version, manifest, blobInfos, messages, 300),
            maxSequence,
            4);
        verifyMessage(version, manifest, blobInfos, messages, {{6, 7}, {10, 12}});

        // Set a limit between the size of the two earlier messages so one
        // will split and the other won't
        messages.clear();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                5, maxSequence, version, manifest, blobInfos, messages, 200),
            maxSequence,
            4);
        verifyMessage(version, manifest, blobInfos, messages, {{6}, {7}, {10, 12}});

        // Set a limit so that all the VLs are sent individually
        messages.clear();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                5, maxSequence, version, manifest, blobInfos, messages, 150),
            maxSequence,
            4);
        verifyMessage(version, manifest, blobInfos, messages, {{6}, {7}, {10}, {12}});

        // Set a limit smaller than some of the messages. Because single
        // messages send regardless, they will all still be sent
        messages.clear();
        verifyBuildMessages(
            ValidatorList::buildValidatorListMessages(
                5, maxSequence, version, manifest, blobInfos, messages, 108),
            maxSequence,
            4);
        verifyMessage(version, manifest, blobInfos, messages, {{6}, {7}, {10}, {12}});
    }

    void
    testQuorumDisabled()  // NOLINT(readability-function-size)
    {
        testcase("Test quorum disabled");

        std::string const siteUri = "testQuorumDisabled.test";
        jtx::Env env(*this);
        auto& app = env.app();

        static constexpr std::size_t kMaxKeys = 20;
        HashSet<NodeID> activeValidators;
        std::vector<Validator> valKeys;
        while (valKeys.size() != kMaxKeys)
        {
            valKeys.push_back(randomValidator());
            activeValidators.emplace(calcNodeID(valKeys.back().masterPublic));
        }

        struct Publisher
        {
            bool revoked;
            PublicKey pubKey;
            std::pair<PublicKey, SecretKey> signingKeys;
            std::string manifest;
            NetClock::time_point expiry = {};  // NOLINT(readability-redundant-member-init)
        };

        // Create ValidatorList with a set of countTotal publishers, of which
        // first countRevoked are revoked and the last one expires early
        auto const makeValidatorList = [&, this](
                                           std::size_t countTotal,
                                           std::size_t countRevoked,
                                           std::size_t listThreshold,
                                           ManifestCache& pubManifests,
                                           ManifestCache& valManifests,
                                           std::optional<Validator> self,
                                           std::vector<Publisher>& publishers  // out
                                           ) -> std::unique_ptr<ValidatorList> {
            auto result = std::make_unique<ValidatorList>(
                valManifests,
                pubManifests,
                env.timeKeeper(),
                app.config().legacy(Sections::kDatabasePath),
                env.journal);

            std::vector<std::string> cfgPublishers;
            for (std::size_t i = 0; i < countTotal; ++i)
            {
                auto const publisherSecret = randomSecretKey();
                auto const publisherPublic = derivePublicKey(KeyType::Ed25519, publisherSecret);
                auto const pubSigningKeys = randomKeyPair(KeyType::Secp256k1);
                cfgPublishers.push_back(strHex(publisherPublic));

                constexpr auto kRevoked = std::numeric_limits<std::uint32_t>::max();
                auto const manifest = base64Encode(makeManifestString(
                    publisherPublic,
                    publisherSecret,
                    pubSigningKeys.first,
                    pubSigningKeys.second,
                    i < countRevoked ? kRevoked : 1));
                publishers.push_back(
                    Publisher{
                        .revoked = i < countRevoked,
                        .pubKey = publisherPublic,
                        .signingKeys = pubSigningKeys,
                        .manifest = manifest,
                    });
            }

            std::vector<std::string> const emptyCfgKeys;
            auto const threshold = listThreshold > 0 ? std::optional(listThreshold) : std::nullopt;
            if (self)
            {
                valManifests.applyManifest(
                    *deserializeManifest(base64Decode(self->manifest)),
                    ManifestRateLimitCapPolicy::Capped);
                BEAST_EXPECT(
                    result->load(self->signingPublic, emptyCfgKeys, cfgPublishers, threshold));
            }
            else
            {
                BEAST_EXPECT(result->load({}, emptyCfgKeys, cfgPublishers, threshold));
            }

            for (std::size_t i = 0; i < countTotal; ++i)
            {
                using namespace std::chrono_literals;
                publishers[i].expiry = env.timeKeeper().now() + (i == countTotal - 1 ? 60s : 3600s);
                auto const blob =
                    makeList(valKeys, 1, publishers[i].expiry.time_since_epoch().count());
                auto const sig = signList(blob, publishers[i].signingKeys);

                BEAST_EXPECT(
                    result
                        ->applyLists(
                            env.current()->rules(),
                            publishers[i].manifest,
                            1,
                            {{blob, sig, {}}},
                            siteUri)
                        .bestDisposition() ==
                    (publishers[i].revoked ? ListDisposition::Untrusted
                                           : ListDisposition::Accepted));
            }

            return result;
        };

        // Test cases use 5 publishers.
        constexpr auto kQuorumDisabled = std::numeric_limits<std::size_t>::max();
        {
            // List threshold = 5 (same as number of trusted publishers)
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                5,  //
                0,
                5,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 5);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 5 (same as number of trusted publishers)
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                0,
                5,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 5);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no trusted validators
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().empty());

            HashSet<NodeID> removed;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 4, 1 publisher is revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[1];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                1,
                4,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 4);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 1);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                if (val.masterPublic != self.masterPublic)
                {
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    removed.insert(calcNodeID(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 3 (default), 2 publishers are revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                5,  //
                2,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 3);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 2);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 3 (default), 2 publishers are revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[5];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                2,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 3);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 2);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                if (val.masterPublic != self.masterPublic)
                {
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    removed.insert(calcNodeID(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 3 (default), 2 publishers are revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                2,
                0,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 3);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 2);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, no trusted validators
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().empty());

            HashSet<NodeID> removed;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 2, 1 publisher is revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                5,  //
                1,
                2,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 1);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed.empty());
        }
        {
            // List threshold = 1
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                5,  //
                0,
                1,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed.empty());
        }
        {
            // List threshold = 1
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[7];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                0,
                1,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed.empty());
        }
        {
            // List threshold = 1
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                5,  //
                0,
                1,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed.empty());
        }

        // Test cases use 2 publishers
        {
            // List threshold = 1, 1 publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                2,  //
                1,
                1,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 1);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 1, 1 publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[5];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                2,  //
                1,
                1,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 1);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                if (val.masterPublic != self.masterPublic)
                {
                    BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    removed.insert(calcNodeID(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 1, 1 publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                2,  //
                1,
                1,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 1);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, no trusted validators
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().empty());

            HashSet<NodeID> removed;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 2 (same as number of trusted publishers)
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                2,  //
                0,
                2,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 2 (same as number of trusted publishers)
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[5];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                2,  //
                0,
                2,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                if (val.masterPublic != self.masterPublic)
                {
                    BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    removed.insert(calcNodeID(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
        {
            // List threshold = 2 (same as number of trusted publishers)
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                2,  //
                0,
                2,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no trusted validators
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().empty());

            HashSet<NodeID> removed;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }

        // Test case for 1 publisher
        {
            // List threshold = 1 (default), no publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                1,  //
                0,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 1);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(!trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }

        // Test case for 3 publishers (for 2 is a block above)
        {
            // List threshold = 2 (default), no publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[2];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                3,  //
                0,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 2);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges const changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());
        }

        // Test case for 4 publishers
        {
            // List threshold = 3 (default), no publisher revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                4,  //
                0,
                0,
                pubManifests,
                valManifests,
                {},
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 3);
            for (auto const& p : publishers)
                BEAST_EXPECT(trustedKeys->trustedPublisher(p.pubKey));

            TrustChanges const changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());
        }

        // Test case for 6 publishers (for 5 is a large block above)
        {
            // List threshold = 4 (default), 2 publishers revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is a random validator
            auto const self = randomValidator();
            auto const keysTotal = valKeys.size() + 1;
            auto trustedKeys = makeValidatorList(
                6,  //
                2,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 4);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 2);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            added.insert(calcNodeID(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - no quorum, only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                removed.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }

        // Test case for 7 publishers
        {
            // List threshold = 4 (default), 3 publishers revoked
            ManifestCache pubManifests;
            ManifestCache valManifests;
            std::vector<Publisher> publishers;
            // Self is in UNL
            auto const self = valKeys[2];
            auto const keysTotal = valKeys.size();
            auto trustedKeys = makeValidatorList(
                7,  //
                3,
                0,
                pubManifests,
                valManifests,
                self,
                publishers);
            BEAST_EXPECT(trustedKeys->getListThreshold() == 4);
            int untrustedCount = 0;
            for (auto const& p : publishers)
            {
                bool const trusted = trustedKeys->trustedPublisher(p.pubKey);
                BEAST_EXPECT(p.revoked ^ trusted);
                untrustedCount += trusted ? 0 : 1;
            }
            BEAST_EXPECT(untrustedCount == 3);

            TrustChanges changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == std::ceil(keysTotal * 0.8f));
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == keysTotal);

            HashSet<NodeID> added;
            for (auto const& val : valKeys)
            {
                BEAST_EXPECT(trustedKeys->trusted(val.masterPublic));
                added.insert(calcNodeID(val.masterPublic));
            }
            BEAST_EXPECT(changes.added == added);
            BEAST_EXPECT(changes.removed.empty());

            // Expire one publisher - only trusted validator is self
            env.timeKeeper().set(publishers.back().expiry);
            changes = trustedKeys->updateTrusted(
                activeValidators,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
            BEAST_EXPECT(trustedKeys->quorum() == kQuorumDisabled);
            BEAST_EXPECT(trustedKeys->getTrustedMasterKeys().size() == 1);

            HashSet<NodeID> removed;
            BEAST_EXPECT(trustedKeys->trusted(self.masterPublic));
            for (auto const& val : valKeys)
            {
                if (val.masterPublic != self.masterPublic)
                {
                    BEAST_EXPECT(trustedKeys->listed(val.masterPublic));
                    BEAST_EXPECT(!trustedKeys->trusted(val.masterPublic));
                    removed.insert(calcNodeID(val.masterPublic));
                }
            }
            BEAST_EXPECT(changes.added.empty());
            BEAST_EXPECT(changes.removed == removed);
        }
    }

    void
    testQuantumGate()
    {
        testcase("Dilithium keys in lists need featureQuantum");
        using namespace std::chrono_literals;

        auto const validator = [](KeyType type) {
            auto const secret = randomSecretKey(type);
            auto const master = derivePublicKey(type, secret);
            auto const signing = randomKeyPair(type);
            return Validator{
                .masterPublic = master,
                .signingPublic = signing.first,
                .manifest = base64Encode(
                    makeManifestString(master, secret, signing.first, signing.second, 1)),
            };
        };

        for (bool const quantum : {false, true})
        {
            auto const all = jtx::testableAmendments();
            jtx::Env env(*this, quantum ? all : all - featureQuantum);
            auto const validUntil = env.timeKeeper().now() + 3600s;
            std::vector<std::string> const noKeys;

            auto const apply = [&](KeyType signingType, KeyType validatorType) {
                ManifestCache manifests;
                auto trustedKeys = std::make_unique<ValidatorList>(
                    manifests,
                    manifests,
                    env.app().getTimeKeeper(),
                    env.app().config().legacy("database_path"),
                    env.journal);
                auto const publisherSecret = randomSecretKey(KeyType::Secp256k1);
                auto const publisherPublic = derivePublicKey(KeyType::Secp256k1, publisherSecret);
                auto const signingKeys = randomKeyPair(signingType);
                auto const manifest = base64Encode(makeManifestString(
                    publisherPublic, publisherSecret, signingKeys.first, signingKeys.second, 1));
                std::vector<std::string> const publisherKeys{strHex(publisherPublic)};
                BEAST_EXPECT(trustedKeys->load({}, noKeys, publisherKeys));

                std::vector<Validator> const list{validator(validatorType)};
                auto const blob = makeList(list, 1, validUntil.time_since_epoch().count());
                auto const result = trustedKeys->applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{.blob = blob, .signature = signList(blob, signingKeys), .manifest = {}}},
                    "quantum.test");
                return std::make_pair(
                    result.bestDisposition(), trustedKeys->listed(list[0].masterPublic));
            };

            // a publisher whose signing key is Dilithium
            auto const [dilPublisher, _] = apply(KeyType::Dilithium, KeyType::Secp256k1);
            BEAST_EXPECT((dilPublisher == ListDisposition::Accepted) == quantum);

            // a secp256k1 publisher listing a Dilithium validator
            auto const [secpPublisher, listed] = apply(KeyType::Secp256k1, KeyType::Dilithium);
            BEAST_EXPECT(secpPublisher == ListDisposition::Accepted);
            BEAST_EXPECT(listed == quantum);
        }
    }

    void
    testQuantumActivation()
    {
        testcase("Lists stored before featureQuantum are rebuilt when it is enabled");
        using namespace std::chrono_literals;

        auto const all = jtx::testableAmendments();
        jtx::Env env(*this, all - featureQuantum);
        Rules const rules = env.current()->rules();
        std::vector<std::string> const noKeys;
        auto const now = env.timeKeeper().now();
        auto const expiration = (now + 3600s).time_since_epoch().count();

        auto const makeValidator = [](KeyType masterType, KeyType signingType) {
            auto const secret = randomSecretKey(masterType);
            auto const master = derivePublicKey(masterType, secret);
            auto const signing = randomKeyPair(signingType);
            return Validator{
                .masterPublic = master,
                .signingPublic = signing.first,
                .manifest = base64Encode(
                    makeManifestString(master, secret, signing.first, signing.second, 1)),
            };
        };

        // A secp256k1 publisher whose manifest names a signing key of `signingType`.
        struct Publisher
        {
            PublicKey masterPublic;
            std::pair<PublicKey, SecretKey> signingKeys;
            std::string manifest;
        };
        auto const makePublisher = [](KeyType signingType) {
            auto const secret = randomSecretKey(KeyType::Secp256k1);
            auto const master = derivePublicKey(KeyType::Secp256k1, secret);
            auto signingKeys = randomKeyPair(signingType);
            auto manifest = base64Encode(
                makeManifestString(master, secret, signingKeys.first, signingKeys.second, 1));
            return Publisher{
                .masterPublic = master,
                .signingKeys = std::move(signingKeys),
                .manifest = std::move(manifest),
            };
        };

        auto const makeValidatorList = [&](ManifestCache& manifests, Publisher const& publisher) {
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy("database_path"),
                env.journal);
            BEAST_EXPECT(trustedKeys->load({}, noKeys, {strHex(publisher.masterPublic)}));
            return trustedKeys;
        };
        auto const apply =
            [&](ValidatorList& trustedKeys, Publisher const& publisher, std::string const& blob) {
                return trustedKeys
                    .applyLists(
                        rules,
                        publisher.manifest,
                        1,
                        {
                            {
                                .blob = blob,
                                .signature = signList(blob, publisher.signingKeys),
                                .manifest = {},
                            },
                        },
                        "activation.test")
                    .bestDisposition();
            };
        auto const updateTrusted =
            [&](ValidatorList& trustedKeys, NetClock::time_point closeTime, bool quantum) {
                return trustedKeys.updateTrusted(
                    {},
                    closeTime,
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter(),
                    quantum);
            };

        {
            // (1) a Dilithium validator in the current list is listed and trusted once Quantum
            // is enabled, with no new sequence from the publisher
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Secp256k1);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const validator = makeValidator(KeyType::Dilithium, KeyType::Dilithium);
            auto const blob = makeList({validator}, 1, expiration);

            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::Accepted);
            BEAST_EXPECT(!trustedKeys->listed(validator.masterPublic));
            updateTrusted(*trustedKeys, now, false);
            BEAST_EXPECT(!trustedKeys->trusted(validator.masterPublic));

            auto const changes = updateTrusted(*trustedKeys, now, true);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->trusted(validator.masterPublic));
            BEAST_EXPECT(changes.added.contains(calcNodeID(validator.masterPublic)));
            BEAST_EXPECT(trustedKeys->getQuorumKeys().second.contains(validator.signingPublic));

            // the same blob again is the same sequence and changes nothing
            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::SameSequence);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->trusted(validator.masterPublic));
        }
        {
            // (2) a trusted Ed25519 master whose manifest names a Dilithium signing key signs
            // with that key once Quantum is enabled
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Secp256k1);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const validator = makeValidator(KeyType::Ed25519, KeyType::Dilithium);
            auto const blob = makeList({validator}, 1, expiration);

            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::Accepted);
            updateTrusted(*trustedKeys, now, false);
            BEAST_EXPECT(trustedKeys->trusted(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->getQuorumKeys().second.contains(validator.masterPublic));

            auto const changes = updateTrusted(*trustedKeys, now, true);
            BEAST_EXPECT(changes.added.empty() && changes.removed.empty());
            auto const signingKeys = trustedKeys->getQuorumKeys().second;
            BEAST_EXPECT(signingKeys.contains(validator.signingPublic));
            BEAST_EXPECT(!signingKeys.contains(validator.masterPublic));
        }
        {
            // (3) a Dilithium validator in a pending list stored before Quantum is listed when
            // that list becomes current
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Secp256k1);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const current = makeValidator(KeyType::Ed25519, KeyType::Secp256k1);
            auto const validator = makeValidator(KeyType::Dilithium, KeyType::Dilithium);
            auto const validFrom = now + 600s;
            auto const currentBlob = makeList({current}, 1, expiration);
            auto const pendingBlob =
                makeList({current, validator}, 2, expiration, validFrom.time_since_epoch().count());

            BEAST_EXPECT(apply(*trustedKeys, publisher, currentBlob) == ListDisposition::Accepted);
            BEAST_EXPECT(apply(*trustedKeys, publisher, pendingBlob) == ListDisposition::Pending);

            updateTrusted(*trustedKeys, now, true);
            BEAST_EXPECT(!trustedKeys->listed(validator.masterPublic));
            updateTrusted(*trustedKeys, validFrom + 1s, true);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->trusted(validator.masterPublic));
        }
        {
            // (4) a list that expired before Quantum is not restored by the rebuild
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Secp256k1);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const legacy = makeValidator(KeyType::Ed25519, KeyType::Secp256k1);
            auto const validator = makeValidator(KeyType::Dilithium, KeyType::Dilithium);
            auto const validUntil = now + 60s;
            auto const blob =
                makeList({legacy, validator}, 1, validUntil.time_since_epoch().count());

            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::Accepted);
            BEAST_EXPECT(trustedKeys->listed(legacy.masterPublic));
            updateTrusted(*trustedKeys, validUntil + 60s, false);
            BEAST_EXPECT(!trustedKeys->listed(legacy.masterPublic));

            updateTrusted(*trustedKeys, validUntil + 60s, true);
            BEAST_EXPECT(!trustedKeys->listed(legacy.masterPublic));
            BEAST_EXPECT(!trustedKeys->listed(validator.masterPublic));
        }
        {
            // (5) a list from a publisher with a Dilithium signing key is invalid before Quantum
            // and accepted once it is enabled
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Dilithium);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const validator = makeValidator(KeyType::Ed25519, KeyType::Secp256k1);
            auto const blob = makeList({validator}, 1, expiration);

            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::Invalid);
            updateTrusted(*trustedKeys, now, true);
            BEAST_EXPECT(apply(*trustedKeys, publisher, blob) == ListDisposition::Accepted);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
        }
        for (bool const expiredBeforeQuantum : {true, false})
        {
            // (6) a Dilithium validator in a pending list stored before Quantum is listed when
            // that list becomes current, though the current list expired before the first round
            // with Quantum (expiredBeforeQuantum) or expires in that round
            ManifestCache manifests;
            auto const publisher = makePublisher(KeyType::Secp256k1);
            auto const trustedKeys = makeValidatorList(manifests, publisher);
            auto const legacy = makeValidator(KeyType::Ed25519, KeyType::Secp256k1);
            auto const validator = makeValidator(KeyType::Dilithium, KeyType::Dilithium);
            auto const validUntil = now + 60s;
            auto const validFrom = now + 600s;
            auto const currentBlob = makeList({legacy}, 1, validUntil.time_since_epoch().count());
            auto const pendingBlob =
                makeList({legacy, validator}, 2, expiration, validFrom.time_since_epoch().count());

            BEAST_EXPECT(apply(*trustedKeys, publisher, currentBlob) == ListDisposition::Accepted);
            BEAST_EXPECT(apply(*trustedKeys, publisher, pendingBlob) == ListDisposition::Pending);
            if (expiredBeforeQuantum)
            {
                updateTrusted(*trustedKeys, validUntil + 1s, false);
                BEAST_EXPECT(!trustedKeys->listed(legacy.masterPublic));
            }

            updateTrusted(*trustedKeys, validFrom + 1s, true);
            BEAST_EXPECT(trustedKeys->listed(legacy.masterPublic));
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->trusted(validator.masterPublic));
        }
    }

    void
    testCacheFileName()
    {
        testcase("Publisher cache file names");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        detail::DirGuard const dir(*this, "test_cache_name");
        std::vector<std::string> const noKeys;

        auto const makeValidatorList = [&](ManifestCache& manifests) {
            return std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                dir.subdir().string(),
                env.journal);
        };
        // the sites a fresh ValidatorList finds in the cache directory for `publisher`
        auto const cachedSites = [&](PublicKey const& publisher) {
            ManifestCache manifests;
            auto const trustedKeys = makeValidatorList(manifests);
            BEAST_EXPECT(trustedKeys->load({}, noKeys, {strHex(publisher)}));
            return trustedKeys->loadLists();
        };

        {
            // a cache file written under the name a 33-byte key had before Dilithium still loads
            auto const publisher = randomKeyPair(KeyType::Ed25519).first;
            auto const name = std::string("cache.") + strHex(publisher);
            std::ofstream(dir.subdir() / name) << "{}";
            auto const sites = cachedSites(publisher);
            BEAST_EXPECTS(sites.size() == 1 && sites[0].ends_with(name), name);
            std::filesystem::remove(dir.subdir() / name);
        }
        {
            // a Dilithium key is too long for a file name, so its cache file is named by its hash
            auto const publisherSecret = randomSecretKey(KeyType::Dilithium);
            auto const publisher = derivePublicKey(KeyType::Dilithium, publisherSecret);
            auto const signingKeys = randomKeyPair(KeyType::Dilithium);
            auto const manifest = base64Encode(makeManifestString(
                publisher, publisherSecret, signingKeys.first, signingKeys.second, 1));

            ManifestCache manifests;
            auto const trustedKeys = makeValidatorList(manifests);
            BEAST_EXPECT(trustedKeys->load({}, noKeys, {strHex(publisher)}));
            auto const expiration = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
            auto const blob = makeList({randomValidator()}, 1, expiration);
            auto const result = trustedKeys->applyLists(
                env.current()->rules(),
                manifest,
                1,
                {{.blob = blob, .signature = signList(blob, signingKeys), .manifest = {}}},
                "cache.test");
            BEAST_EXPECT(result.bestDisposition() == ListDisposition::Accepted);

            Sha256Hasher h;
            h(publisher.data(), publisher.size());
            auto const name = std::string("cache.") + strHex(Sha256Hasher::result_type(h));
            BEAST_EXPECT(std::filesystem::exists(dir.subdir() / name));
            auto const sites = cachedSites(publisher);
            BEAST_EXPECTS(sites.size() == 1 && sites[0].ends_with(name), name);
            std::filesystem::remove(dir.subdir() / name);
        }
    }

    void
    testMalformedLists()
    {
        testcase("Lists with malformed signatures, JSON and entries");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        ManifestCache manifests;
        auto trustedKeys = std::make_unique<ValidatorList>(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy("database_path"),
            env.journal);
        auto const publisherSecret = randomSecretKey(KeyType::Secp256k1);
        auto const publisherPublic = derivePublicKey(KeyType::Secp256k1, publisherSecret);
        auto const signingKeys = randomKeyPair(KeyType::Secp256k1);
        auto const manifest = base64Encode(makeManifestString(
            publisherPublic, publisherSecret, signingKeys.first, signingKeys.second, 1));
        std::vector<std::string> const noKeys;
        BEAST_EXPECT(trustedKeys->load({}, noKeys, {strHex(publisherPublic)}));

        auto const expiration = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
        auto const apply = [&](std::string const& blob, std::string const& sig) {
            return trustedKeys
                ->applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{.blob = blob, .signature = sig, .manifest = {}}},
                    "malformed.test")
                .bestDisposition();
        };

        // a signature that is not hex, and a signed blob that is not JSON
        auto const goodBlob = makeList({randomValidator()}, 1, expiration);
        BEAST_EXPECT(apply(goodBlob, "not hex") == ListDisposition::Invalid);
        auto const notJson = base64Encode("not json");
        BEAST_EXPECT(apply(notJson, signList(notJson, signingKeys)) == ListDisposition::Invalid);

        // an entry whose key is not hex is skipped, and an entry whose manifest does not decode
        // is still listed
        auto const listedKey = randomNode();
        std::string const data = R"({"sequence":2,"expiration":)" + std::to_string(expiration) +
            R"(,"validators":[{"validation_public_key":"not hex"},{"validation_public_key":")" +
            strHex(listedKey) + R"(","manifest":")" + base64Encode("not a manifest") + R"("}]})";
        auto const blob = base64Encode(data);
        BEAST_EXPECT(apply(blob, signList(blob, signingKeys)) == ListDisposition::Accepted);
        BEAST_EXPECT(trustedKeys->listed(listedKey));
    }

public:
    void
    testUovValidatorManifestInList()
    {
        testcase("A list carries no uov validator manifest");
        using namespace std::chrono_literals;

        ManifestCache validatorManifests;
        ManifestCache publisherManifests;
        jtx::Env env(*this);
        auto trustedKeys = std::make_unique<ValidatorList>(
            validatorManifests,
            publisherManifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);

        auto const publisher = randomKeyPair(KeyType::Ed25519);
        auto const publisherSigning = randomKeyPair(KeyType::Secp256k1);
        auto const manifest = base64Encode(makeManifestString(
            publisher.first, publisher.second, publisherSigning.first, publisherSigning.second, 1));
        BEAST_EXPECT(trustedKeys->load({}, {}, {strHex(publisher.first)}));

        // One validator with a uov signing key, one with a key a PublicKey holds.
        auto const uovMaster = randomKeyPair(KeyType::Secp256k1);
        auto const uovSigning = jtx::randomUOVValidatorKey();
        Validator const uov{
            .masterPublic = uovMaster.first,
            .signingPublic = uovSigning.reference,
            .manifest = base64Encode(jtx::uovValidatorManifest(uovMaster, uovSigning, 1)),
        };
        auto const other = randomValidator();

        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const validUntil = env.timeKeeper().now() + 3600s;
        auto const blob = makeList({uov, other}, 1, validUntil.time_since_epoch().count());
        BEAST_EXPECT(
            trustedKeys
                ->applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{blob, signList(blob, publisherSigning), {}}},
                    "uov.test")
                .bestDisposition() == ListDisposition::Accepted);

        // Both validators are listed; only the other manifest is applied.
        BEAST_EXPECT(trustedKeys->listed(uovMaster.first));
        BEAST_EXPECT(trustedKeys->listed(other.masterPublic));
        BEAST_EXPECT(validatorManifests.getSigningKey(uovMaster.first) == uovMaster.first);
        BEAST_EXPECT(validatorManifests.getSigningKey(other.masterPublic) == other.signingPublic);

        // With QuantumUOV a listed validator reference is a uov master key; an account
        // reference is left out, and the rest of the list is kept.
        PublicKey const validatorReference = uovSigning.reference;
        PublicKey const accountReference{
            makeSlice(pq::makeReference(pq::calcAccountID(makeSlice(uovSigning.keyForm))))};
        auto const third = randomValidator();
        auto const withReferences = makeList(
            {
                Validator{
                    .masterPublic = validatorReference,
                    .signingPublic = validatorReference,
                    .manifest = {},
                },
                Validator{
                    .masterPublic = accountReference,
                    .signingPublic = accountReference,
                    .manifest = {},
                },
                third,
            },
            2,
            validUntil.time_since_epoch().count());
        BEAST_EXPECT(
            trustedKeys
                ->applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{withReferences, signList(withReferences, publisherSigning), {}}},
                    "uov.test")
                .bestDisposition() == ListDisposition::Accepted);
        BEAST_EXPECT(trustedKeys->listed(third.masterPublic));
        BEAST_EXPECT(trustedKeys->listed(validatorReference));
        BEAST_EXPECT(!trustedKeys->listed(accountReference));

        // [validators] takes a validator reference in hex, and the validators output gives it
        // in hex. The Base58 form of a reference, and an account reference, are refused.
        auto const configure = [&](std::string const& line) {
            ManifestCache manifests;
            ValidatorList configured(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            if (!configured.load({}, {line}, {}))
                return json::Value{};
            return configured.getJson();
        };
        auto const configured = configure(strHex(validatorReference) + " a uov validator");
        BEAST_EXPECTS(
            configured[jss::local_static_keys].size() == 1 &&
                configured[jss::local_static_keys][0u] == strHex(validatorReference),
            to_string(configured));
        for (auto const& line : {
                 toBase58(TokenType::NodePublic, validatorReference),
                 toBase58(TokenType::NodePublic, accountReference),
                 strHex(accountReference),
             })
        {
            BEAST_EXPECT(configure(line).isNull());
        }
    }

    void
    testUovValidatorMaster()
    {
        testcase("A list moves trust from a secp256k1 master to a uov master");
        using namespace std::chrono_literals;

        jtx::Env env(*this);

        auto const publisher = randomKeyPair(KeyType::Ed25519);
        auto const publisherSigning = randomKeyPair(KeyType::Secp256k1);
        auto const manifest = base64Encode(makeManifestString(
            publisher.first, publisher.second, publisherSigning.first, publisherSigning.second, 1));

        // A validator's secp256k1 master K1, and the uov master K2 its operator moves to.
        auto const k1 = randomValidator();
        auto const k2 = jtx::randomUOVValidatorKey();
        Validator const uov{
            .masterPublic = k2.reference,
            .signingPublic = k2.reference,
            .manifest = {},
        };
        auto const other = randomValidator();
        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();

        for (bool const uovEnabled : {false, true})
        {
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            ValidatorList trustedKeys(
                validatorManifests,
                publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.first)}));

            auto const apply = [&](std::string const& blob) {
                return trustedKeys
                    .applyLists(
                        env.current()->rules(),
                        manifest,
                        2,
                        {
                            {
                                .blob = blob,
                                .signature = signList(blob, publisherSigning),
                                .manifest = {},
                            },
                        },
                        "uov-master.test")
                    .bestDisposition();
            };
            auto const updateTrusted = [&] {
                return trustedKeys.updateTrusted(
                    {},
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter(),
                    false,
                    uovEnabled);
            };

            BEAST_EXPECT(apply(makeList({k1, other}, 1, validUntil)) == ListDisposition::Accepted);
            auto changes = updateTrusted();
            BEAST_EXPECT(changes.added == asNodeIDs({k1.masterPublic, other.masterPublic}));

            // The next list names K2 in place of K1. Trust moves from K1 to K2, by the
            // NodeID of its reference; while uov master keys are not trusted, K2 is listed
            // and not trusted.
            BEAST_EXPECT(apply(makeList({uov, other}, 2, validUntil)) == ListDisposition::Accepted);
            changes = updateTrusted();
            BEAST_EXPECT(changes.removed == asNodeIDs({k1.masterPublic}));
            BEAST_EXPECT(
                changes.added == (uovEnabled ? asNodeIDs({k2.reference}) : HashSet<NodeID>{}));
            BEAST_EXPECT(!trustedKeys.trusted(k1.masterPublic));
            BEAST_EXPECT(trustedKeys.trusted(other.masterPublic));
            BEAST_EXPECT(trustedKeys.listed(k2.reference));
            BEAST_EXPECT(trustedKeys.trusted(k2.reference) == uovEnabled);

            if (uovEnabled)
            {
                auto const jv = trustedKeys.getJson();
                auto const& trusted = jv[jss::trusted_validator_keys];
                BEAST_EXPECTS(
                    std::ranges::any_of(
                        trusted,
                        [&k2](json::Value const& key) { return key == strHex(k2.reference); }),
                    to_string(jv));
            }
        }

        // One list names K1 and K2. K2 is listed with it, and trusted from the round in which
        // uov master keys are trusted, with no new list.
        {
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            ValidatorList trustedKeys(
                validatorManifests,
                publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.first)}));
            auto const blob = makeList({k1, uov}, 1, validUntil);
            BEAST_EXPECT(
                trustedKeys
                    .applyLists(
                        env.current()->rules(),
                        manifest,
                        2,
                        {{.blob = blob,
                          .signature = signList(blob, publisherSigning),
                          .manifest = {}}},
                        "uov-master.test")
                    .bestDisposition() == ListDisposition::Accepted);
            auto const updateTrusted = [&](bool uovMastersTrusted) {
                trustedKeys.updateTrusted(
                    {},
                    env.timeKeeper().now(),
                    env.app().getOPs(),
                    env.app().getOverlay(),
                    env.app().getHashRouter(),
                    false,
                    uovMastersTrusted);
            };

            updateTrusted(false);
            BEAST_EXPECT(trustedKeys.listed(k2.reference));
            BEAST_EXPECT(trustedKeys.trusted(k1.masterPublic));
            BEAST_EXPECT(!trustedKeys.trusted(k2.reference));

            updateTrusted(true);
            BEAST_EXPECT(trustedKeys.trusted(k1.masterPublic));
            BEAST_EXPECT(trustedKeys.trusted(k2.reference));
        }
    }

    void
    testUovDelistedKeyReleased()
    {
        testcase("A de-listed validator's uov key is not kept expanded");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        auto const publisher = randomKeyPair(KeyType::Ed25519);
        auto const publisherSigning = randomKeyPair(KeyType::Secp256k1);
        auto const manifest = base64Encode(makeManifestString(
            publisher.first, publisher.second, publisherSigning.first, publisherSigning.second, 1));
        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();

        // A validator with a secp256k1 master and a uov signing key, and another validator.
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = jtx::randomUOVValidatorKey();
        Validator const uov{
            .masterPublic = master.first,
            .signingPublic = signing.reference,
            .manifest = {},
        };
        auto const other = randomValidator();

        ManifestCache validatorManifests;
        ManifestCache publisherManifests;
        ValidatorList trustedKeys(
            validatorManifests,
            publisherManifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.first)}));
        auto m = deserializeManifest(jtx::uovValidatorManifest(master, signing, 1));
        BEAST_EXPECT(m);
        if (!m)
            return;
        BEAST_EXPECT(
            validatorManifests.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);

        auto const apply = [&](std::string const& blob) {
            return trustedKeys
                .applyLists(
                    env.current()->rules(),
                    manifest,
                    2,
                    {
                        {
                            .blob = blob,
                            .signature = signList(blob, publisherSigning),
                            .manifest = {},
                        },
                    },
                    "uov-delisted.test")
                .bestDisposition();
        };
        auto const updateTrusted = [&] {
            return trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                true);
        };

        BEAST_EXPECT(apply(makeList({uov, other}, 1, validUntil)) == ListDisposition::Accepted);
        updateTrusted();
        BEAST_EXPECT(trustedKeys.trusted(master.first));
        BEAST_EXPECT(pq::isExpansionCached(makeSlice(signing.keyForm)));

        // The next list drops the validator: its key's expansion is released.
        BEAST_EXPECT(apply(makeList({other}, 2, validUntil)) == ListDisposition::Accepted);
        auto const changes = updateTrusted();
        BEAST_EXPECT(changes.removed.contains(calcNodeID(master.first)));
        BEAST_EXPECT(!pq::isExpansionCached(makeSlice(signing.keyForm)));
    }

    void
    testUovRetrustedKeyRetained()
    {
        testcase("A validator trusted again keeps its uov key expanded");

        // A uov master listed in [validators] by its reference, with a uov signing key. It
        // leaves trust while QuantumUOV is off and comes back when it is on, with no new list.
        jtx::Env env(*this);
        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();
        ManifestCache validatorManifests;
        ManifestCache publisherManifests;
        ValidatorList trustedKeys(
            validatorManifests,
            publisherManifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        BEAST_EXPECT(trustedKeys.load({}, {strHex(master.reference)}, {}));
        auto m = deserializeManifest(jtx::uovMasterManifest(master, signing, 1));
        BEAST_EXPECT(m);
        if (!m)
            return;
        BEAST_EXPECT(
            validatorManifests.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);

        auto const updateTrusted = [&](bool uov) {
            return trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                uov);
        };
        auto const form = makeSlice(signing.keyForm);

        updateTrusted(true);
        BEAST_EXPECT(trustedKeys.trusted(master.reference));
        BEAST_EXPECT(pq::isExpansionCached(form));

        updateTrusted(false);
        BEAST_EXPECT(!trustedKeys.trusted(master.reference));
        BEAST_EXPECT(!pq::isExpansionCached(form));

        updateTrusted(true);
        BEAST_EXPECT(trustedKeys.trusted(master.reference));
        BEAST_EXPECT(pq::isExpansionCached(form));

        // A check by the key expands nothing.
        UInt256 const digest{9};
        auto const sig = jtx::uovSign(signing, Slice(digest.data(), digest.size()));
        auto const before = pq::expansionCount();
        BEAST_EXPECT(pq::verify(form, Slice(digest.data(), digest.size()), makeSlice(sig)));
        BEAST_EXPECT(pq::expansionCount() == before);
    }

    void
    testUovListingGate()
    {
        testcase("A uov validator listed by config is trusted only with QuantumUOV");

        jtx::Env env(*this);
        auto const configured = jtx::randomUOVValidatorKey();
        auto const local = jtx::randomUOVValidatorKey();
        auto const secp = randomValidator();

        for (bool const uovEnabled : {false, true})
        {
            // A 0xF2 reference in [validators], and a local uov signing key that has no
            // manifest, so it is its own master key.
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            ValidatorList trustedKeys(
                validatorManifests,
                publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load(
                local.reference,
                {strHex(configured.reference), toBase58(TokenType::NodePublic, secp.masterPublic)},
                {}));

            auto const changes = trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                uovEnabled);

            BEAST_EXPECT(trustedKeys.listed(configured.reference));
            BEAST_EXPECT(trustedKeys.trusted(secp.masterPublic));
            BEAST_EXPECT(trustedKeys.trusted(configured.reference) == uovEnabled);
            BEAST_EXPECT(trustedKeys.trusted(local.reference) == uovEnabled);
            BEAST_EXPECT(
                changes.added ==
                (uovEnabled ? asNodeIDs({secp.masterPublic, configured.reference, local.reference})
                            : asNodeIDs({secp.masterPublic})));
        }

        // 5 secp256k1 keys and 30 references in [validators]: the quorum is 80% of the 35
        // while uov master keys are trusted, and 80% of the 5 while they are not.
        std::vector<std::string> listed;
        for (int i = 0; i < 5; ++i)
            listed.push_back(toBase58(TokenType::NodePublic, randomValidator().masterPublic));
        for (std::size_t i = 0; i < 30; ++i)
        {
            Blob reference(pq::kValidatorReferenceBytes);
            reference[0] = pq::kValidatorReferencePrefix;
            auto const hash = sha512Half(i);
            std::copy(hash.begin(), hash.end(), reference.begin() + 1);
            listed.push_back(strHex(reference));
        }
        for (bool const uovMastersTrusted : {true, false})
        {
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            ValidatorList trustedKeys(
                validatorManifests,
                publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, listed, {}));
            trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                uovMastersTrusted);
            BEAST_EXPECTS(
                trustedKeys.quorum() == (uovMastersTrusted ? 28 : 4),
                std::to_string(trustedKeys.quorum()));
        }
    }

    void
    testUovPublisherKeyForms()
    {
        testcase("A publisher key is classical or a uov validator reference");

        jtx::Env env(*this);
        Blob accountReference(pq::kReferenceBytes, 0x11);
        accountReference[0] = pq::kReferencePrefix;
        auto const validatorReference = jtx::randomUOVValidatorKey().reference;

        auto const load = [&](std::string const& key) {
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            auto trustedKeys = std::make_unique<ValidatorList>(
                validatorManifests,
                publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            return trustedKeys->load({}, {}, {key});
        };

        // [validator_list_keys] takes the 0xF2 reference, not the 0xF1 form.
        BEAST_EXPECT(load(strHex(validatorReference)));
        BEAST_EXPECT(!load(strHex(accountReference)));

        // /vl/<key> serves no list for the 0xF1 form.
        ManifestCache validatorManifests;
        ManifestCache publisherManifests;
        ValidatorList trustedKeys(
            validatorManifests,
            publisherManifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        BEAST_EXPECT(!trustedKeys.getAvailable(strHex(accountReference)));
    }

    // A uov publisher: its uov master key and a signing key, uov or of another type.
    struct UovPublisher
    {
        jtx::UOVValidatorKey master;
        std::optional<jtx::UOVValidatorKey> uovSigning;
        std::optional<std::pair<PublicKey, SecretKey>> signing;
        std::string manifest;

        [[nodiscard]] std::string
        sign(std::string const& blob) const
        {
            auto const data = base64Decode(blob);
            if (uovSigning)
                return strHex(jtx::uovSign(*uovSigning, makeSlice(data)));
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) one of the two is set
            return signList(blob, *signing);
        }
    };

    // A publisher whose master key is uov and whose signing key is uov when `signingType` is
    // unset, or of `signingType`.
    static UovPublisher
    makeUovPublisher(std::optional<KeyType> signingType = std::nullopt)
    {
        auto master = jtx::randomUOVValidatorKey();
        if (!signingType)
        {
            auto signing = jtx::randomUOVValidatorKey();
            auto manifest = base64Encode(jtx::uovMasterManifest(master, signing, 1));
            return {
                .master = std::move(master),
                .uovSigning = std::move(signing),
                .signing = std::nullopt,
                .manifest = std::move(manifest),
            };
        }
        auto signing = randomKeyPair(*signingType);
        auto manifest = base64Encode(jtx::uovMasterManifest(master, signing, 1));
        return {
            .master = std::move(master),
            .uovSigning = std::nullopt,
            .signing = std::move(signing),
            .manifest = std::move(manifest),
        };
    }

    void
    testUovPublisher()
    {
        testcase("A uov publisher configured by its reference");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        auto const expiration = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
        std::vector<std::string> const noKeys;

        struct Lists
        {
            ManifestCache validatorManifests;
            ManifestCache publisherManifests;
            std::unique_ptr<ValidatorList> trustedKeys;
        };
        // A ValidatorList whose only publisher is the one `publisherKey` names in hex.
        auto const makeLists = [&](std::string const& publisherKey) {
            auto lists = std::make_unique<Lists>();
            lists->trustedKeys = std::make_unique<ValidatorList>(
                lists->validatorManifests,
                lists->publisherManifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(lists->trustedKeys->load({}, noKeys, {publisherKey}));
            return lists;
        };
        auto const apply = [&](ValidatorList& trustedKeys,
                               std::string const& manifest,
                               std::string const& blob,
                               std::string const& signature) {
            return trustedKeys
                .applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{.blob = blob, .signature = signature, .manifest = {}}},
                    "uov-publisher.test")
                .bestDisposition();
        };

        {
            // A list from a publisher whose master and signing keys are uov, configured by the
            // 66 hex characters of its reference, is accepted.
            auto const publisher = makeUovPublisher();
            auto const reference = strHex(publisher.master.reference);
            BEAST_EXPECT(reference.size() == 66);
            auto const lists = makeLists(reference);
            BEAST_EXPECT(lists->trustedKeys->trustedPublisher(publisher.master.reference));

            // Its manifest is larger than a manifest with no uov key.
            BEAST_EXPECT(
                publisher.manifest.size() >
                base64::encodedSize(maxManifestBytes(EnabledAlgorithms::alwaysEnabled())));

            // The validator's manifest entry is the publisher's own manifest: a uov master key
            // is refused for a validator and accepted for a publisher.
            auto validator = randomValidator();
            validator.manifest = publisher.manifest;
            auto const blob = makeList({validator}, 1, expiration);
            BEAST_EXPECT(
                apply(*lists->trustedKeys, publisher.manifest, blob, publisher.sign(blob)) ==
                ListDisposition::Accepted);
            BEAST_EXPECT(lists->trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(lists->publisherManifests.getManifest(publisher.master.reference));
            BEAST_EXPECT(!lists->validatorManifests.getManifest(publisher.master.reference));

            // The list is available under the reference.
            auto const available = lists->trustedKeys->getAvailable(reference, 1);
            BEAST_EXPECT(available && (*available)[jss::public_key] == reference);
        }
        for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519})
        {
            // A uov master key over a secp256k1 or Ed25519 signing key is refused: the uov
            // master protects nothing the classical signing key signs.
            auto const publisher = makeUovPublisher(type);
            auto const lists = makeLists(strHex(publisher.master.reference));
            auto const validator = randomValidator();
            auto const blob = makeList({validator}, 1, expiration);
            BEAST_EXPECT(
                apply(*lists->trustedKeys, publisher.manifest, blob, publisher.sign(blob)) ==
                ListDisposition::Invalid);
            BEAST_EXPECT(!lists->trustedKeys->listed(validator.masterPublic));
        }
        {
            // A manifest whose master key form hashes to another reference is not the
            // configured publisher's.
            auto const configured = makeUovPublisher();
            auto const other = makeUovPublisher();
            auto const lists = makeLists(strHex(configured.master.reference));
            auto const validator = randomValidator();
            auto const blob = makeList({validator}, 1, expiration);
            BEAST_EXPECT(
                apply(*lists->trustedKeys, other.manifest, blob, other.sign(blob)) ==
                ListDisposition::Untrusted);
            BEAST_EXPECT(!lists->trustedKeys->listed(validator.masterPublic));
        }
        for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519})
        {
            // A uov signing key under a secp256k1 or Ed25519 master key, the transition step,
            // is accepted with QuantumUOV.
            auto const master = randomKeyPair(type);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = base64Encode(jtx::uovValidatorManifest(master, signing, 1));
            auto const lists = makeLists(strHex(master.first));
            auto const validator = randomValidator();
            auto const blob = makeList({validator}, 1, expiration);
            auto const signature = strHex(jtx::uovSign(signing, makeSlice(base64Decode(blob))));
            BEAST_EXPECT(
                apply(*lists->trustedKeys, manifest, blob, signature) == ListDisposition::Accepted);
            BEAST_EXPECT(lists->trustedKeys->listed(validator.masterPublic));
        }
        {
            // A publisher manifest longer than the base64 of 96,000 bytes is refused before it is
            // decoded.
            auto const publisher = makeUovPublisher();
            test::StreamSink sink;
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                beast::Journal{sink});
            BEAST_EXPECT(trustedKeys.load({}, noKeys, {strHex(publisher.master.reference)}));
            auto const blob = makeList({randomValidator()}, 1, expiration);
            auto oversized = publisher.manifest;
            oversized.resize(kMaxManifestBase64 + 1, 'A');
            BEAST_EXPECT(
                apply(trustedKeys, oversized, blob, publisher.sign(blob)) ==
                ListDisposition::Invalid);
            BEAST_EXPECTS(
                sink.messages().str().contains("UNL manifest exceeds maximum size"),
                sink.messages().str());
        }
    }

    void
    testUovPublisherActivation()
    {
        testcase("A list from a uov publisher is applied without QuantumUOV");
        using namespace std::chrono_literals;

        jtx::Env env(*this, jtx::testableAmendments() - featureQuantumUOV);
        auto const now = env.timeKeeper().now();
        auto const expiration = (now + 3600s).time_since_epoch().count();
        std::vector<std::string> const noKeys;

        auto const makeValidatorList = [&](ManifestCache& manifests,
                                           std::vector<std::string> const& publishers) {
            auto trustedKeys = std::make_unique<ValidatorList>(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys->load({}, noKeys, publishers));
            return trustedKeys;
        };
        auto const apply = [&](ValidatorList& trustedKeys,
                               std::string const& manifest,
                               std::string const& blob,
                               std::string const& signature) {
            return trustedKeys
                .applyLists(
                    env.current()->rules(),
                    manifest,
                    1,
                    {{.blob = blob, .signature = signature, .manifest = {}}},
                    "uov-activation.test")
                .bestDisposition();
        };

        {
            // A publisher configured by its 0xF2 reference: its list is applied.
            ManifestCache manifests;
            auto const publisher = makeUovPublisher();
            auto const trustedKeys =
                makeValidatorList(manifests, {strHex(publisher.master.reference)});
            auto const validator = randomValidator();
            auto const blob = makeList({validator}, 1, expiration);
            auto const signature = publisher.sign(blob);
            BEAST_EXPECT(
                apply(*trustedKeys, publisher.manifest, blob, signature) ==
                ListDisposition::Accepted);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(trustedKeys->trustedPublisher(publisher.master.reference));

            // The same list, with a character after the blob that base64 does not read, is
            // the same sequence.
            BEAST_EXPECT(
                apply(*trustedKeys, publisher.manifest, blob + "!", signature) ==
                ListDisposition::SameSequence);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
        }
        {
            // A list signed by the signing key that a newer publisher manifest replaced, and
            // sent with the older manifest, is refused. The current list stays.
            ManifestCache manifests;
            auto const master = jtx::randomUOVValidatorKey();
            auto const replaced = jtx::randomUOVValidatorKey();
            auto const current = jtx::randomUOVValidatorKey();
            auto const replacedManifest = base64Encode(jtx::uovMasterManifest(master, replaced, 1));
            auto const currentManifest = base64Encode(jtx::uovMasterManifest(master, current, 2));
            auto const sign = [](jtx::UOVValidatorKey const& key, std::string const& blob) {
                return strHex(jtx::uovSign(key, makeSlice(base64Decode(blob))));
            };
            auto const trustedKeys = makeValidatorList(manifests, {strHex(master.reference)});

            auto const first = randomValidator();
            auto const firstBlob = makeList({first}, 1, expiration);
            BEAST_EXPECT(
                apply(*trustedKeys, currentManifest, firstBlob, sign(current, firstBlob)) ==
                ListDisposition::Accepted);

            auto const second = randomValidator();
            auto const secondBlob = makeList({second}, 2, expiration);
            BEAST_EXPECT(
                apply(*trustedKeys, replacedManifest, secondBlob, sign(replaced, secondBlob)) ==
                ListDisposition::Invalid);
            BEAST_EXPECT(trustedKeys->listed(first.masterPublic));
            BEAST_EXPECT(!trustedKeys->listed(second.masterPublic));
        }
        {
            // A secp256k1 publisher and a uov publisher. The secp256k1 publisher's list
            // expires, which blocks the UNL; its next list unblocks it, because the uov
            // publisher's list is applied too.
            ManifestCache manifests;
            auto const classical = makePublisher();
            auto const publisher = makeUovPublisher();
            auto const trustedKeys = makeValidatorList(
                manifests, {strHex(classical.master.first), strHex(publisher.master.reference)});
            auto const validator = randomValidator();

            auto const uovBlob = makeList({validator}, 1, expiration);
            BEAST_EXPECT(
                apply(*trustedKeys, publisher.manifest, uovBlob, publisher.sign(uovBlob)) ==
                ListDisposition::Accepted);
            auto const shortBlob = makeList({validator}, 1, (now + 60s).time_since_epoch().count());
            BEAST_EXPECT(
                apply(
                    *trustedKeys,
                    classical.manifest,
                    shortBlob,
                    signList(shortBlob, classical.signing)) == ListDisposition::Accepted);

            auto& ops = env.app().getOPs();
            trustedKeys->updateTrusted(
                {},
                now + 120s,
                ops,
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                false);
            BEAST_EXPECT(ops.isUNLBlocked());

            auto const nextBlob = makeList({validator}, 2, expiration);
            BEAST_EXPECT(
                trustedKeys
                    ->applyListsAndBroadcast(
                        env.current()->rules(),
                        classical.manifest,
                        1,
                        {{.blob = nextBlob,
                          .signature = signList(nextBlob, classical.signing),
                          .manifest = {}}},
                        "uov-activation.test",
                        UInt256{1},
                        env.app().getOverlay(),
                        env.app().getHashRouter(),
                        ops)
                    .bestDisposition() == ListDisposition::Accepted);
            BEAST_EXPECT(!ops.isUNLBlocked());
        }
        for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519})
        {
            // A publisher with a secp256k1 or Ed25519 master key and a uov signing key: its
            // list is applied.
            ManifestCache manifests;
            auto const master = randomKeyPair(type);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = base64Encode(jtx::uovValidatorManifest(master, signing, 1));
            auto const trustedKeys = makeValidatorList(manifests, {strHex(master.first)});
            auto const validator = randomValidator();
            auto const blob = makeList({validator}, 1, expiration);
            auto const signature = strHex(jtx::uovSign(signing, makeSlice(base64Decode(blob))));
            BEAST_EXPECT(
                apply(*trustedKeys, manifest, blob, signature) == ListDisposition::Accepted);
            BEAST_EXPECT(trustedKeys->listed(validator.masterPublic));
        }
    }

    // A publisher with an Ed25519 master key and a secp256k1 signing key, and the base64 of
    // its manifest with sequence 1.
    struct Publisher
    {
        std::pair<PublicKey, SecretKey> master;
        std::pair<PublicKey, SecretKey> signing;
        std::string manifest;
    };

    static Publisher
    makePublisher()
    {
        auto master = randomKeyPair(KeyType::Ed25519);
        auto signing = randomKeyPair(KeyType::Secp256k1);
        auto manifest = base64Encode(
            makeManifestString(master.first, master.second, signing.first, signing.second, 1));
        return {
            .master = std::move(master),
            .signing = std::move(signing),
            .manifest = std::move(manifest),
        };
    }

    // Rules with no amendment, for a call that parses a list outside an Env.
    static Rules const&
    noRules()
    {
        static std::unordered_set<uint256, beast::Uhash<>> const kPresets{};
        static Rules const kRules{kPresets};
        return kRules;
    }

    // Apply one version 2 list that `publisher` signed, under the publisher's manifest.
    static ValidatorList::PublisherListStats
    applyOne(ValidatorList& trustedKeys, Publisher const& publisher, std::string const& blob)
    {
        return trustedKeys.applyLists(
            noRules(),
            publisher.manifest,
            2,
            {{.blob = blob, .signature = signList(blob, publisher.signing), .manifest = {}}},
            "publisher.test");
    }

    void
    testListDispositionText()
    {
        testcase("The text of each ListDisposition");

        std::vector<std::pair<ListDisposition, std::string>> const expected{
            {ListDisposition::Accepted, "accepted"},
            {ListDisposition::Expired, "expired"},
            {ListDisposition::SameSequence, "same_sequence"},
            {ListDisposition::Pending, "pending"},
            {ListDisposition::KnownSequence, "known_sequence"},
            {ListDisposition::UnsupportedVersion, "unsupported_version"},
            {ListDisposition::Untrusted, "untrusted"},
            {ListDisposition::Stale, "stale"},
            {ListDisposition::Invalid, "invalid"},
            // A value that is no enumerator.
            // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
            {static_cast<ListDisposition>(99), "unknown"},
        };
        for (auto const& [disposition, text] : expected)
            BEAST_EXPECTS(to_string(disposition) == text, to_string(disposition));
    }

    void
    testLoadDuplicatesAndLocal()
    {
        testcase("Load skips a repeated publisher key and the local validator's keys");

        jtx::Env env(*this);
        test::StreamSink sink{beast::Severity::Trace};
        beast::Journal const journal{sink};
        auto const format = [](PublicKey const& key) {
            return toBase58(TokenType::NodePublic, key);
        };

        {
            // The same publisher key twice: the second one is skipped and the load succeeds.
            // Two publishers give a threshold of 1; three would give 2.
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                journal);
            auto const publisher = randomMasterKey();
            auto const other = randomMasterKey();
            BEAST_EXPECT(
                trustedKeys.load({}, {}, {strHex(publisher), strHex(other), strHex(publisher)}));
            BEAST_EXPECT(trustedKeys.trustedPublisher(publisher));
            BEAST_EXPECT(trustedKeys.trustedPublisher(other));
            BEAST_EXPECTS(trustedKeys.count() == 2, std::to_string(trustedKeys.count()));
            BEAST_EXPECTS(
                trustedKeys.getListThreshold() == 1,
                std::to_string(trustedKeys.getListThreshold()));
        }
        {
            // [validators] names the local validator's signing key and its master key. Both
            // are listed as the local key, and neither is a key of the config list.
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                journal);
            auto const localMaster = randomKeyPair(KeyType::Ed25519);
            auto const localSigning = randomKeyPair(KeyType::Secp256k1);
            auto m = deserializeManifest(makeManifestString(
                localMaster.first, localMaster.second, localSigning.first, localSigning.second, 1));
            BEAST_EXPECT(m);
            if (!m)
                return;
            BEAST_EXPECT(
                manifests.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
            auto const other = randomNode();

            BEAST_EXPECT(trustedKeys.load(
                localSigning.first,
                {format(localSigning.first), format(localMaster.first), format(other)},
                {}));
            BEAST_EXPECT(trustedKeys.localPublicKey() == localMaster.first);
            BEAST_EXPECT(trustedKeys.listed(localSigning.first));
            BEAST_EXPECT(trustedKeys.listed(localMaster.first));
            BEAST_EXPECT(trustedKeys.listed(other));

            auto const jv = trustedKeys.getJson();
            auto const& staticKeys = jv[jss::local_static_keys];
            BEAST_EXPECTS(
                staticKeys.size() == 1 && staticKeys[0u] == format(other), to_string(staticKeys));
        }
    }

    void
    testBroadcastSkipsExpired()
    {
        testcase("applyListsAndBroadcast for an expired list and for a first pending list");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const now = env.timeKeeper().now();
        auto const publisher = makePublisher();
        auto const hexPublic = strHex(publisher.master.first);
        auto const validator = randomValidator();

        auto const applyAndBroadcast = [&](ValidatorList& trustedKeys,
                                           std::string const& blob,
                                           UInt256 const& hash) {
            return trustedKeys.applyListsAndBroadcast(
                env.current()->rules(),
                publisher.manifest,
                2,
                {{.blob = blob, .signature = signList(blob, publisher.signing), .manifest = {}}},
                "broadcast.test",
                hash,
                env.app().getOverlay(),
                env.app().getHashRouter(),
                env.app().getOPs());
        };

        {
            // A list that expires now is applied as the publisher's expired list. Its status
            // is Expired, which is not above Expired, so the list is passed to the broadcast:
            // the hash router has already been asked to relay the hash.
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {hexPublic}));

            UInt256 const hash{1};
            auto const result = applyAndBroadcast(
                trustedKeys, makeList({validator}, 1, now.time_since_epoch().count()), hash);
            BEAST_EXPECTS(
                result.bestDisposition() == ListDisposition::Expired,
                to_string(result.bestDisposition()));
            BEAST_EXPECT(result.status == PublisherStatus::Expired);
            BEAST_EXPECT(result.publisherKey == publisher.master.first);
            BEAST_EXPECTS(result.sequence == 1, std::to_string(result.sequence));
            BEAST_EXPECT(trustedKeys.listed(validator.masterPublic));
            BEAST_EXPECT(!trustedKeys.getAvailable(hexPublic));
            BEAST_EXPECT(!env.app().getHashRouter().shouldRelay(hash));
        }
        {
            // The first list of a publisher is pending. The publisher's status is still
            // Unavailable, so nothing is broadcast: the hash router has not seen the hash.
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {hexPublic}));

            UInt256 const hash{2};
            auto const result = applyAndBroadcast(
                trustedKeys,
                makeList(
                    {validator},
                    1,
                    (now + 7200s).time_since_epoch().count(),
                    (now + 3600s).time_since_epoch().count()),
                hash);
            BEAST_EXPECTS(
                result.bestDisposition() == ListDisposition::Pending,
                to_string(result.bestDisposition()));
            BEAST_EXPECT(result.status == PublisherStatus::Unavailable);
            BEAST_EXPECT(result.publisherKey == publisher.master.first);
            BEAST_EXPECTS(result.sequence == 1, std::to_string(result.sequence));
            BEAST_EXPECT(!trustedKeys.listed(validator.masterPublic));
            BEAST_EXPECT(env.app().getHashRouter().shouldRelay(hash).has_value());
        }
    }

    void
    testRemainingCleanup()
    {
        testcase("Pending lists are dropped, reordered and applied from the remaining lists");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        auto const publisher = makePublisher();
        auto const hexPublic = strHex(publisher.master.first);
        BEAST_EXPECT(trustedKeys.load({}, {}, {hexPublic}));

        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const now = env.timeKeeper().now();
        auto const at = [&now](std::chrono::seconds offset) -> std::size_t {
            return (now + offset).time_since_epoch().count();
        };

        auto const v1 = randomValidator();
        auto const v2 = randomValidator();
        auto const v2Early = randomValidator();
        auto const v3 = randomValidator();
        auto const v4 = randomValidator();
        // Sequence 1 is valid now. Sequence 3 becomes valid before sequence 2 does.
        auto const blob1 = makeList({v1}, 1, at(7200s));
        auto const blob2 = makeList({v2}, 2, at(5600s), at(2000s));
        auto const blob3 = makeList({v3}, 3, at(4600s), at(1000s));
        // Another list with sequence 2, which becomes valid before sequence 3 does.
        auto const blob2Early = makeList({v2Early}, 2, at(4100s), at(500s));
        auto const blob4 = makeList({v4}, 4, at(6600s), at(3000s));

        auto const apply = [&](std::string const& blob) {
            return applyOne(trustedKeys, publisher, blob).bestDisposition();
        };
        // The blobs the publisher's lists are served with: the current list first.
        auto const expectAvailable = [&](std::vector<std::string> const& expected, int line) {
            std::vector<std::string> blobs;
            if (auto const available = trustedKeys.getAvailable(hexPublic, 2))
            {
                for (auto const& entry : (*available)[jss::blobs_v2])
                    blobs.push_back(entry[jss::blob].asString());
            }
            BEAST_EXPECTS(
                blobs == expected,
                "line " + std::to_string(line) + ": " + std::to_string(blobs.size()) + " blobs");
        };

        auto disposition = apply(blob1);
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        disposition = apply(blob2);
        BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
        expectAvailable({blob1, blob2}, __LINE__);

        // Sequence 3 becomes valid first, so the pending sequence 2 is dropped.
        disposition = apply(blob3);
        BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
        expectAvailable({blob1, blob3}, __LINE__);

        // Sequence 2 again: it is below the highest sequence seen and does not become valid
        // before the list with that sequence, so it is a known sequence and stays dropped.
        disposition = apply(blob2);
        BEAST_EXPECTS(disposition == ListDisposition::KnownSequence, to_string(disposition));
        expectAvailable({blob1, blob3}, __LINE__);

        // A list with sequence 2 that becomes valid before sequence 3 is pending.
        disposition = apply(blob2Early);
        BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
        expectAvailable({blob1, blob2Early, blob3}, __LINE__);

        disposition = apply(blob4);
        BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
        expectAvailable({blob1, blob2Early, blob3, blob4}, __LINE__);
        BEAST_EXPECT(trustedKeys.listed(v1.masterPublic));
        BEAST_EXPECT(!trustedKeys.listed(v4.masterPublic));

        // Sequence 4 is received again after it became valid, before any round moved it to
        // the current list. It is taken from the remaining lists and becomes the current list;
        // the pending lists with a lower sequence are dropped.
        env.timeKeeper().set(now + 3001s);
        disposition = apply(blob4);
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        expectAvailable({blob4}, __LINE__);
        BEAST_EXPECT(trustedKeys.listed(v4.masterPublic));
        BEAST_EXPECT(!trustedKeys.listed(v1.masterPublic));
        BEAST_EXPECT(!trustedKeys.listed(v2Early.masterPublic));
        BEAST_EXPECT(!trustedKeys.listed(v3.masterPublic));
    }

    void
    testUpdatePublisherListCounts()
    {
        testcase("A publisher list changes the count of lists that name each key");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            beast::Journal{sink});
        auto const first = makePublisher();
        auto const second = makePublisher();
        // A key is trusted when both publishers list it.
        BEAST_EXPECT(trustedKeys.load(
            {}, {}, {strHex(first.master.first), strHex(second.master.first)}, std::size_t(2)));

        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
        auto const apply = [&](Publisher const& publisher, std::string const& blob) {
            return applyOne(trustedKeys, publisher, blob).bestDisposition();
        };
        auto const updateTrusted = [&] {
            return trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());
        };

        auto const shared = randomValidator();
        auto const onlyFirst = randomValidator();

        // Both publishers list `shared`: two lists name it.
        auto disposition = apply(first, makeList({shared, onlyFirst}, 1, validUntil));
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        disposition = apply(second, makeList({shared}, 1, validUntil));
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        updateTrusted();
        BEAST_EXPECT(trustedKeys.trusted(shared.masterPublic));
        BEAST_EXPECT(trustedKeys.listed(onlyFirst.masterPublic));
        BEAST_EXPECT(!trustedKeys.trusted(onlyFirst.masterPublic));

        // The first publisher's next list drops `shared`: one list names it, so it is still
        // listed and no longer trusted.
        disposition = apply(first, makeList({onlyFirst}, 2, validUntil));
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        updateTrusted();
        BEAST_EXPECT(trustedKeys.listed(shared.masterPublic));
        BEAST_EXPECT(!trustedKeys.trusted(shared.masterPublic));

        // A list with no validator is accepted and leaves the publisher's list empty.
        auto const empty = base64Encode(
            R"({"sequence":3,"expiration":)" + std::to_string(validUntil) + R"(,"validators":[]})");
        disposition = apply(first, empty);
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(!trustedKeys.listed(onlyFirst.masterPublic));
        BEAST_EXPECT(trustedKeys.listed(shared.masterPublic));

        // A list names a validator and carries a manifest of it whose master signature is
        // by another key. The validator is listed; its manifest is not applied.
        auto const master = randomKeyPair(KeyType::Ed25519);
        auto const signing = randomKeyPair(KeyType::Secp256k1);
        Validator const badManifest{
            .masterPublic = master.first,
            .signingPublic = signing.first,
            .manifest = base64Encode(makeManifestString(
                master.first, randomSecretKey(), signing.first, signing.second, 1)),
        };
        disposition = apply(first, makeList({badManifest}, 4, validUntil));
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(trustedKeys.listed(master.first));
        BEAST_EXPECT(!trustedKeys.listed(signing.first));
        BEAST_EXPECT(manifests.getSigningKey(master.first) == master.first);
    }

    void
    testPublisherSequenceStale()
    {
        testcase("A list below the publisher's sequence is stale");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        auto const publisher = makePublisher();
        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();

        {
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.master.first)}));

            auto const current = randomValidator();
            auto const older = randomValidator();
            auto const accepted =
                applyOne(trustedKeys, publisher, makeList({current}, 5, validUntil));
            BEAST_EXPECTS(
                accepted.bestDisposition() == ListDisposition::Accepted,
                to_string(accepted.bestDisposition()));

            // The result of a stale list names no publisher and no sequence.
            auto const stale = applyOne(trustedKeys, publisher, makeList({older}, 3, validUntil));
            BEAST_EXPECTS(
                stale.bestDisposition() == ListDisposition::Stale,
                to_string(stale.bestDisposition()));
            BEAST_EXPECT(!stale.publisherKey);
            BEAST_EXPECT(stale.status == PublisherStatus::Unavailable);
            BEAST_EXPECTS(stale.sequence == 0, std::to_string(stale.sequence));
            BEAST_EXPECT(trustedKeys.listed(current.masterPublic));
            BEAST_EXPECT(!trustedKeys.listed(older.masterPublic));
        }
        {
            // A publisher with no list has sequence 0. A list with sequence 0 is the same
            // sequence, and its result names no publisher: the publisher has no highest
            // sequence yet.
            ManifestCache manifests;
            ValidatorList trustedKeys(
                manifests,
                manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                env.journal);
            BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.master.first)}));

            auto const validator = randomValidator();
            auto const same =
                applyOne(trustedKeys, publisher, makeList({validator}, 0, validUntil));
            BEAST_EXPECTS(
                same.bestDisposition() == ListDisposition::SameSequence,
                to_string(same.bestDisposition()));
            BEAST_EXPECT(!same.publisherKey);
            BEAST_EXPECT(!trustedKeys.listed(validator.masterPublic));
        }
    }

    void
    testValidatorEntryShapes()
    {
        testcase("Entries of a list that are not a validator are skipped");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            beast::Journal{sink});
        auto const publisher = makePublisher();
        BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.master.first)}));
        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();

        auto const manifestNotText = randomValidator();
        auto const bareString = randomValidator();
        auto const noKey = randomValidator();
        auto const keyOnly = randomValidator();
        auto const whole = randomValidator();

        std::string list =
            R"({"sequence":1,"expiration":)" + std::to_string(validUntil) + R"(,"validators":[)";
        // The key is a number.
        list += R"({"validation_public_key":7},)";
        // The key is valid and the manifest is a number.
        list += R"({"validation_public_key":")" + strHex(manifestNotText.masterPublic) +
            R"(","manifest":7},)";
        // A string in place of an object.
        list += "\"" + strHex(bareString.masterPublic) + "\",";
        // An object with no key.
        list += R"({"manifest":")" + noKey.manifest + "\"},";
        // The key is not hex.
        list += R"({"validation_public_key":"not hex"},)";
        // A key with no manifest.
        list += R"({"validation_public_key":")" + strHex(keyOnly.masterPublic) + "\"},";
        // A key with its manifest.
        list += R"({"validation_public_key":")" + strHex(whole.masterPublic) + R"(","manifest":")" +
            whole.manifest + "\"}";
        list += "]}";

        auto const disposition =
            applyOne(trustedKeys, publisher, base64Encode(list)).bestDisposition();
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));

        // The key with a manifest that is a number is listed, with no manifest applied.
        BEAST_EXPECT(trustedKeys.listed(manifestNotText.masterPublic));
        BEAST_EXPECT(
            manifests.getSigningKey(manifestNotText.masterPublic) == manifestNotText.masterPublic);
        BEAST_EXPECT(!trustedKeys.listed(bareString.masterPublic));
        BEAST_EXPECT(!trustedKeys.listed(noKey.masterPublic));
        BEAST_EXPECT(manifests.getSigningKey(noKey.masterPublic) == noKey.masterPublic);
        BEAST_EXPECT(trustedKeys.listed(keyOnly.masterPublic));
        BEAST_EXPECT(trustedKeys.listed(whole.masterPublic));
        BEAST_EXPECT(trustedKeys.listed(whole.signingPublic));

        // Three keys are listed: the publisher's list holds no other entry.
        auto const jv = trustedKeys.getJson();
        auto const& listed = jv[jss::publisher_lists][0u][jss::list];
        BEAST_EXPECTS(listed.size() == 3, to_string(listed));
    }

    void
    testUovEntryTrustedWithoutNewList()
    {
        testcase("A uov entry of a list is trusted with no new list");
        using namespace std::chrono_literals;

        jtx::Env env(*this);

        ManifestCache validatorManifests;
        ManifestCache publisherManifests;
        ValidatorList trustedKeys(
            validatorManifests,
            publisherManifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        auto const publisher = makePublisher();
        BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.master.first)}));
        auto const validUntil = (env.timeKeeper().now() + 3600s).time_since_epoch().count();

        auto const k2 = jtx::randomUOVValidatorKey();
        Validator const uov{
            .masterPublic = k2.reference,
            .signingPublic = k2.reference,
            .manifest = {},
        };
        auto const other = randomValidator();
        auto const updateTrusted = [&](bool uovMastersTrusted) {
            return trustedKeys.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                false,
                uovMastersTrusted);
        };

        // The list is accepted with its uov entry, which is listed and not trusted.
        auto const disposition =
            applyOne(trustedKeys, publisher, makeList({uov, other}, 1, validUntil))
                .bestDisposition();
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        updateTrusted(false);
        BEAST_EXPECT(trustedKeys.listed(k2.reference));
        BEAST_EXPECT(!trustedKeys.trusted(k2.reference));
        BEAST_EXPECT(trustedKeys.trusted(other.masterPublic));

        // A round in which uov master keys are trusted: the entry is trusted with no new list.
        updateTrusted(true);
        BEAST_EXPECT(trustedKeys.trusted(k2.reference));
        BEAST_EXPECT(trustedKeys.trusted(other.masterPublic));
    }

    void
    testPublisherManifestPaths()
    {
        testcase("Lists refused for the publisher's manifest, signature or blob");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        test::StreamSink sink{beast::Severity::Trace};
        beast::Journal const journal{sink};
        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const now = env.timeKeeper().now();
        auto const validUntil = (now + 7200s).time_since_epoch().count();

        struct Lists
        {
            ManifestCache manifests;
            std::unique_ptr<ValidatorList> trustedKeys;
        };
        auto const makeLists = [&](Publisher const& publisher) {
            auto lists = std::make_unique<Lists>();
            lists->trustedKeys = std::make_unique<ValidatorList>(
                lists->manifests,
                lists->manifests,
                env.app().getTimeKeeper(),
                env.app().config().legacy(Sections::kDatabasePath),
                journal);
            BEAST_EXPECT(lists->trustedKeys->load({}, {}, {strHex(publisher.master.first)}));
            return lists;
        };
        auto const apply = [&](ValidatorList& trustedKeys,
                               std::string const& manifest,
                               std::string const& blob,
                               std::string const& signature) {
            return trustedKeys
                .applyLists(
                    env.current()->rules(),
                    manifest,
                    2,
                    {{.blob = blob, .signature = signature, .manifest = {}}},
                    "publisher-manifest.test")
                .bestDisposition();
        };

        {
            // A publisher with a current list and a pending list revokes its master key.
            auto const publisher = makePublisher();
            auto const lists = makeLists(publisher);
            auto& trustedKeys = *lists->trustedKeys;
            auto const hexPublic = strHex(publisher.master.first);
            auto const current = randomValidator();
            auto const pending = randomValidator();
            auto const revoked = randomValidator();

            auto disposition = applyOne(trustedKeys, publisher, makeList({current}, 1, validUntil))
                                   .bestDisposition();
            BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
            disposition = applyOne(
                              trustedKeys,
                              publisher,
                              makeList(
                                  {pending},
                                  2,
                                  (now + 10800s).time_since_epoch().count(),
                                  (now + 3600s).time_since_epoch().count()))
                              .bestDisposition();
            BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
            {
                auto const jv = trustedKeys.getJson();
                auto const& collection = jv[jss::publisher_lists][0u];
                BEAST_EXPECTS(collection[jss::remaining].size() == 1, to_string(collection));
            }

            auto const revocation =
                base64Encode(makeRevocationString(publisher.master.first, publisher.master.second));
            auto const blob = makeList({revoked}, 3, validUntil);
            auto const signature = signList(blob, publisher.signing);
            disposition = apply(trustedKeys, revocation, blob, signature);
            BEAST_EXPECTS(disposition == ListDisposition::Untrusted, to_string(disposition));
            BEAST_EXPECT(!trustedKeys.trustedPublisher(publisher.master.first));
            BEAST_EXPECT(!trustedKeys.listed(current.masterPublic));
            BEAST_EXPECT(!trustedKeys.listed(revoked.masterPublic));
            BEAST_EXPECT(!trustedKeys.getAvailable(hexPublic));
            {
                auto const jv = trustedKeys.getJson();
                auto const& collection = jv[jss::publisher_lists][0u];
                BEAST_EXPECTS(!collection.isMember(jss::remaining), to_string(collection));
            }

            // The revocation again is no new manifest. The list is refused the same way.
            disposition = apply(trustedKeys, revocation, blob, signature);
            BEAST_EXPECTS(disposition == ListDisposition::Untrusted, to_string(disposition));
            BEAST_EXPECT(!trustedKeys.listed(revoked.masterPublic));
        }
        {
            // A publisher manifest whose master signature is by another key.
            auto const publisher = makePublisher();
            auto const lists = makeLists(publisher);
            auto const validator = randomValidator();
            auto const manifest = base64Encode(makeManifestString(
                publisher.master.first,
                randomSecretKey(),
                publisher.signing.first,
                publisher.signing.second,
                1));
            auto const blob = makeList({validator}, 1, validUntil);
            auto const disposition =
                apply(*lists->trustedKeys, manifest, blob, signList(blob, publisher.signing));
            BEAST_EXPECTS(disposition == ListDisposition::Untrusted, to_string(disposition));
            BEAST_EXPECT(!lists->trustedKeys->listed(validator.masterPublic));
        }
        {
            // The publisher's manifest is good. The signature or the blob is not.
            auto const publisher = makePublisher();
            auto const lists = makeLists(publisher);
            auto const validator = randomValidator();
            std::string const validators = R"("validators":[{"validation_public_key":")" +
                strHex(validator.masterPublic) + R"(","manifest":")" + validator.manifest + "\"}]";
            std::string const sequence = R"("sequence":1)";
            std::string const expires = R"("expiration":)" + std::to_string(validUntil);
            auto const signedBlob = [&publisher](std::string const& text) {
                auto const blob = base64Encode(text);
                return std::make_pair(blob, signList(blob, publisher.signing));
            };

            struct Refused
            {
                std::string what;
                std::pair<std::string, std::string> blobAndSignature;
            };
            std::vector<Refused> const refused{
                {"a signature that is not hex", {makeList({validator}, 1, validUntil), "ZZ"}},
                {"a blob that is not JSON", signedBlob("not json")},
                {"no sequence", signedBlob("{" + expires + "," + validators + "}")},
                {"a sequence that is a string",
                 signedBlob(R"({"sequence":"1",)" + expires + "," + validators + "}")},
                {"no expiration", signedBlob("{" + sequence + "," + validators + "}")},
                {"an expiration that is a string",
                 signedBlob("{" + sequence + R"(,"expiration":"never",)" + validators + "}")},
                {"an effective time that is a string",
                 signedBlob(
                     "{" + sequence + "," + expires + R"(,"effective":"now",)" + validators + "}")},
                {"no validators", signedBlob("{" + sequence + "," + expires + "}")},
                {"validators that are a number",
                 signedBlob("{" + sequence + "," + expires + R"(,"validators":7})")},
            };
            for (auto const& r : refused)
            {
                auto const disposition = apply(
                    *lists->trustedKeys,
                    publisher.manifest,
                    r.blobAndSignature.first,
                    r.blobAndSignature.second);
                BEAST_EXPECTS(
                    disposition == ListDisposition::Invalid,
                    r.what + ": " + to_string(disposition));
            }
            BEAST_EXPECT(!lists->trustedKeys->listed(validator.masterPublic));
            BEAST_EXPECT(!lists->trustedKeys->getAvailable(strHex(publisher.master.first)));
        }
    }

    void
    testGetJsonExpiration()
    {
        testcase("The list status is active until the list expires");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        auto const publisher = makePublisher();
        BEAST_EXPECT(trustedKeys.load({}, {}, {strHex(publisher.master.first)}));

        auto const now = env.timeKeeper().now();
        auto const validUntil = now + 3600s;
        auto const disposition =
            applyOne(
                trustedKeys,
                publisher,
                makeList({randomValidator()}, 1, validUntil.time_since_epoch().count()))
                .bestDisposition();
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));

        auto jv = trustedKeys.getJson()[jss::validator_list];
        BEAST_EXPECTS(jv[jss::status] == "active", to_string(jv));
        BEAST_EXPECTS(jv[jss::count] == 1, to_string(jv));

        // One second before the list expires it is active; at that time it is expired.
        env.timeKeeper().set(validUntil - 1s);
        jv = trustedKeys.getJson()[jss::validator_list];
        BEAST_EXPECTS(jv[jss::status] == "active", to_string(jv));

        env.timeKeeper().set(validUntil);
        jv = trustedKeys.getJson()[jss::validator_list];
        BEAST_EXPECTS(jv[jss::status] == "expired", to_string(jv));
    }

    void
    testGetJsonSigningKeys()
    {
        testcase("The signing keys shown are those of listed validators that are not revoked");

        jtx::Env env(*this);
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            env.journal);
        auto const format = [](PublicKey const& key) {
            return toBase58(TokenType::NodePublic, key);
        };

        // Two validators listed by config: one with a manifest, one whose master key is
        // revoked. A third validator has a manifest and is not listed.
        auto const active = randomValidator();
        auto const revoked = randomKeyPair(KeyType::Ed25519);
        auto const unlisted = randomValidator();
        BEAST_EXPECT(
            trustedKeys.load({}, {format(active.masterPublic), format(revoked.first)}, {}));

        for (auto const& serialized : {
                 base64Decode(active.manifest),
                 makeRevocationString(revoked.first, revoked.second),
                 base64Decode(unlisted.manifest),
             })
        {
            auto m = deserializeManifest(serialized);
            BEAST_EXPECT(m);
            if (!m)
                return;
            BEAST_EXPECT(
                manifests.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
        }

        auto const jv = trustedKeys.getJson();
        auto const& signingKeys = jv[jss::signing_keys];
        BEAST_EXPECTS(signingKeys.size() == 1, to_string(signingKeys));
        BEAST_EXPECTS(
            signingKeys[format(active.masterPublic)] == format(active.signingPublic),
            to_string(signingKeys));
    }

    void
    testUpdateTrustedExpiredCandidate()
    {
        testcase("A pending list that is expired when it becomes current lists no validator");
        using namespace std::chrono_literals;

        jtx::Env env(*this);
        test::StreamSink sink{beast::Severity::Trace};
        ManifestCache manifests;
        ValidatorList trustedKeys(
            manifests,
            manifests,
            env.app().getTimeKeeper(),
            env.app().config().legacy(Sections::kDatabasePath),
            beast::Journal{sink});
        auto const publisher = makePublisher();
        auto const hexPublic = strHex(publisher.master.first);
        BEAST_EXPECT(trustedKeys.load({}, {}, {hexPublic}));

        env.timeKeeper().set(env.timeKeeper().now() + 1s);
        auto const now = env.timeKeeper().now();
        auto const validFrom = now + 600s;
        auto const validUntil = now + 1200s;

        // The publisher's first list is pending.
        auto const validator = randomValidator();
        auto const disposition = applyOne(
                                     trustedKeys,
                                     publisher,
                                     makeList(
                                         {validator},
                                         1,
                                         validUntil.time_since_epoch().count(),
                                         validFrom.time_since_epoch().count()))
                                     .bestDisposition();
        BEAST_EXPECTS(disposition == ListDisposition::Pending, to_string(disposition));
        BEAST_EXPECT(!env.app().getOPs().isUNLBlocked());

        // The round whose close time is the list's expiration makes the list current, and
        // finds it expired.
        auto const changes = trustedKeys.updateTrusted(
            {}, validUntil, env.app().getOPs(), env.app().getOverlay(), env.app().getHashRouter());
        BEAST_EXPECT(changes.added.empty());
        BEAST_EXPECT(!trustedKeys.listed(validator.masterPublic));
        BEAST_EXPECT(!trustedKeys.trusted(validator.masterPublic));
        BEAST_EXPECT(trustedKeys.trustedPublisher(publisher.master.first));
        BEAST_EXPECT(!trustedKeys.getAvailable(hexPublic));
        BEAST_EXPECT(env.app().getOPs().isUNLBlocked());

        // The list is the publisher's current list, with no validator in it.
        auto const jv = trustedKeys.getJson();
        auto const& lists = jv[jss::publisher_lists][0u];
        BEAST_EXPECTS(lists[jss::seq] == 1, to_string(lists));
        BEAST_EXPECTS(lists[jss::list].size() == 0, to_string(lists));
        BEAST_EXPECTS(!lists.isMember(jss::remaining), to_string(lists));
    }

    void
    run() override
    {
        for (auto const keyType : {std::optional<KeyType>{}, std::optional{KeyType::Dilithium}})
        {
            validatorKeyType_ = keyType;
            testGenesisQuorum();
            testConfigLoad();
            testApplyLists();
            testGetAvailable();
            testUpdateTrusted();
            testExpires();
            testNegativeUNL();
            testSha512Hash();
            testBuildMessages();
            testQuorumDisabled();
        }
        testQuantumGate();
        testQuantumActivation();
        testCacheFileName();
        testMalformedLists();
        // The uov cases make their own validator keys, as before the Dilithium pass.
        validatorKeyType_.reset();
        testUovValidatorManifestInList();
        testUovValidatorMaster();
        testUovListingGate();
        testUovRetrustedKeyRetained();
        testUovDelistedKeyReleased();
        testUovPublisherKeyForms();
        testUovPublisher();
        testUovPublisherActivation();
        testListDispositionText();
        testLoadDuplicatesAndLocal();
        testBroadcastSkipsExpired();
        testRemainingCleanup();
        testUpdatePublisherListCounts();
        testPublisherSequenceStale();
        testValidatorEntryShapes();
        testUovEntryTrustedWithoutNewList();
        testPublisherManifestPaths();
        testGetJsonExpiration();
        testGetJsonSigningKeys();
        testUpdateTrustedExpiredCandidate();
    }
};  // namespace test

BEAST_DEFINE_TESTSUITE(ValidatorList, app, xrpl);

}  // namespace xrpl::test
