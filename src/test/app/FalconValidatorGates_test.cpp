#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/detail/ManifestLookup.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

// The gates where a Falcon key enters as a validator or publisher key: the manifest key checks,
// SetManifest, the ledger manifest lookup and the validator list. Each refuses a Falcon key while
// featureQuantumFalcon is disabled, though Quantum, QuantumUOV and OnChainManifests are enabled,
// and QuantumFalcon does not stand in for Quantum. Each refuses an ML-DSA-65 key, an account key,
// with every amendment enabled.
class FalconValidatorGates_test : public beast::unit_test::Suite
{
    using Presets = std::unordered_set<uint256, beast::Uhash<>>;
    using KeyPair = std::pair<PublicKey, SecretKey>;

    // The serialized manifest of master key `master` over signing key `signing`.
    static std::string
    makeManifestString(KeyPair const& master, KeyPair const& signing, std::uint32_t seq)
    {
        auto const masterType = publicKeyType(master.first);
        auto const signingType = publicKeyType(signing.first);
        if (!masterType || !signingType)
            Throw<std::invalid_argument>("makeManifestString: unknown key type");

        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = master.first;
        st[sfSigningPubKey] = signing.first;
        sign(st, HashPrefix::Manifest, *signingType, signing.second);
        sign(st, HashPrefix::Manifest, *masterType, master.second, sfMasterSignature);
        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    // SetManifest takes a manifest only on a network with an ID.
    static std::unique_ptr<Config>
    manifestConfig(std::unique_ptr<Config> cfg)
    {
        cfg->networkId = 21337;
        return cfg;
    }

    // validatorKeysEnabled and manifestKeysEnabled take a Falcon key only with QuantumFalcon, and
    // a Dilithium key only with Quantum.
    void
    testManifestKeys()
    {
        testcase("Manifest keys follow QuantumFalcon");
        auto const secp = randomKeyPair(KeyType::Secp256k1);
        auto const secpSigning = randomKeyPair(KeyType::Secp256k1);
        auto const falcon = randomKeyPair(KeyType::Falcon);
        auto const falconSigning = randomKeyPair(KeyType::Falcon);
        auto const dilithiumSigning = randomKeyPair(KeyType::Dilithium);

        Presets const others{featureQuantum, featureQuantumUOV, featureOnChainManifests};
        Presets const falconOnly{featureQuantumFalcon};
        Rules const withoutFalcon{others};
        Rules const withFalconOnly{falconOnly};

        struct Case
        {
            char const* what;
            std::string manifest;
            bool withoutFalcon;
            bool withFalconOnly;
        };
        for (auto const& c : {
                 Case{
                     .what = "secp256k1 over Falcon",
                     .manifest = makeManifestString(secp, falconSigning, 1),
                     .withoutFalcon = false,
                     .withFalconOnly = true},
                 Case{
                     .what = "Falcon over secp256k1",
                     .manifest = makeManifestString(falcon, secpSigning, 1),
                     .withoutFalcon = false,
                     .withFalconOnly = true},
                 Case{
                     .what = "Falcon over Falcon",
                     .manifest = makeManifestString(falcon, falconSigning, 1),
                     .withoutFalcon = false,
                     .withFalconOnly = true},
                 Case{
                     .what = "secp256k1 over Dilithium",
                     .manifest = makeManifestString(secp, dilithiumSigning, 1),
                     .withoutFalcon = true,
                     .withFalconOnly = false},
             })
        {
            auto const m = deserializeManifest(c.manifest);
            if (!BEAST_EXPECTS(m && m->verify(), c.what))
                continue;
            BEAST_EXPECTS(validatorKeysEnabled(*m, withoutFalcon) == c.withoutFalcon, c.what);
            BEAST_EXPECTS(validatorKeysEnabled(*m, withFalconOnly) == c.withFalconOnly, c.what);
            BEAST_EXPECTS(
                manifestKeysEnabled(*m, true, true, false, false, false) == c.withoutFalcon,
                c.what);
            BEAST_EXPECTS(
                manifestKeysEnabled(*m, false, false, true, false, false) == c.withFalconOnly,
                c.what);
        }
    }

    // SetManifest refuses a manifest with a Falcon key without QuantumFalcon, and one with a
    // Dilithium key with QuantumFalcon and without Quantum.
    void
    testSetManifest()
    {
        using namespace jtx;
        auto const all = testableAmendments();
        auto const falconSigning = randomKeyPair(KeyType::Falcon);
        auto const dilithiumSigning = randomKeyPair(KeyType::Dilithium);
        struct Case
        {
            char const* what;
            FeatureBitset features;
            KeyPair const* signing;
            bool stored;
        };
        for (auto const& c : {
                 Case{
                     .what = "Falcon without QuantumFalcon",
                     .features = all - featureQuantumFalcon,
                     .signing = &falconSigning,
                     .stored = false},
                 Case{
                     .what = "Falcon with QuantumFalcon",
                     .features = all,
                     .signing = &falconSigning,
                     .stored = true},
                 Case{
                     .what = "Dilithium without Quantum",
                     .features = all - featureQuantum,
                     .signing = &dilithiumSigning,
                     .stored = false},
             })
        {
            testcase << "SetManifest, " << c.what;
            Env env{*this, envconfig(manifestConfig), c.features};
            auto const master = randomKeyPair(KeyType::Secp256k1);
            env.fund(XRP(1000), noripple(Account{"master", calcAccountID(master.first)}));
            env.close();

            auto const result =
                submitManifest(env, makeManifestString(master, *c.signing, 1))[jss::engine_result];
            BEAST_EXPECTS(result == (c.stored ? "tesSUCCESS" : "temMALFORMED"), result.asString());
            env.close();
            BEAST_EXPECT((env.le(keylet::manifest(master.first)) != nullptr) == c.stored);
        }
    }

    // Trusts the validator of `masterKey` in the Env's validator list.
    static void
    trust(jtx::Env& env, PublicKey const& masterKey)
    {
        auto& validators = env.app().getValidators();
        if (!validators.load(std::nullopt, {toNodePublicText(masterKey)}, {}))
            Throw<std::runtime_error>("trust: the validator key does not load");
        std::ignore = validators.updateTrusted(
            {},
            env.timeKeeper().now(),
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter(),
            true,
            true,
            true);
    }

    // ManifestLookup applies a trusted manifest it reads from the last validated ledger only when
    // the rules of that ledger take its keys.
    void
    testManifestLookup()
    {
        using namespace jtx;
        Env env{*this, envconfig(manifestConfig), testableAmendments()};
        auto const falconMaster = randomKeyPair(KeyType::Secp256k1);
        auto const falconSigning = randomKeyPair(KeyType::Falcon);
        auto const dilithiumMaster = randomKeyPair(KeyType::Secp256k1);
        auto const dilithiumSigning = randomKeyPair(KeyType::Dilithium);
        env.fund(
            XRP(1000),
            noripple(Account{"falconMaster", calcAccountID(falconMaster.first)}),
            noripple(Account{"dilithiumMaster", calcAccountID(dilithiumMaster.first)}));
        env.close();
        BEAST_EXPECT(
            submitManifest(
                env, makeManifestString(falconMaster, falconSigning, 1))[jss::engine_result] ==
            "tesSUCCESS");
        BEAST_EXPECT(
            submitManifest(
                env,
                makeManifestString(dilithiumMaster, dilithiumSigning, 1))[jss::engine_result] ==
            "tesSUCCESS");
        env.close();
        trust(env, falconMaster.first);
        trust(env, dilithiumMaster.first);

        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;

        // A reference no manifest names: its miss adds the job that applies the trusted copies.
        Blob reference{pq::kValidatorReferencePrefix};
        reference.resize(33, 0x5A);
        PublicKey const missed{makeSlice(reference)};

        Presets const withoutFalcon{featureOnChainManifests, featureQuantumUOV, featureQuantum};
        Presets const withoutQuantum{
            featureOnChainManifests, featureQuantumUOV, featureQuantumFalcon};
        struct Case
        {
            char const* what;
            Presets const* presets;
            bool falcon;
            bool dilithium;
        };
        for (auto const& c : {
                 Case{
                     .what = "without QuantumFalcon",
                     .presets = &withoutFalcon,
                     .falcon = false,
                     .dilithium = true},
                 Case{
                     .what = "without Quantum",
                     .presets = &withoutQuantum,
                     .falcon = true,
                     .dilithium = false},
             })
        {
            testcase << "ManifestLookup, " << c.what;
            std::shared_ptr<ReadView const> const view =
                std::make_shared<OpenView const>(kOpenLedger, Rules{*c.presets}, validated);
            ManifestCache cache;
            ManifestLookup lookup{env.journal};
            BEAST_EXPECT(!lookup.keyFromLedger(
                missed, view, cache, env.app().getValidators(), env.app().getJobQueue()));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(
                (cache.getSigningKey(falconMaster.first) == falconSigning.first) == c.falcon);
            BEAST_EXPECT(
                (cache.getSigningKey(dilithiumMaster.first) == dilithiumSigning.first) ==
                c.dilithium);
        }
    }

    // A validator list of one validator, published by `publisher` and signed with its signing key.
    struct List
    {
        std::string manifest;
        std::string blob;
        std::string signature;
    };

    static List
    makeList(
        jtx::Env& env,
        KeyPair const& publisher,
        KeyPair const& publisherSigning,
        PublicKey const& validator,
        std::string const& validatorManifest)
    {
        using namespace std::chrono_literals;
        auto const now = env.timeKeeper().now();
        std::string const data = R"({"sequence":1,"effective":)" +
            std::to_string(now.time_since_epoch().count()) +
            ",\"expiration\":" + std::to_string((now + 365 * 24h).time_since_epoch().count()) +
            R"(,"validators":[{"validation_public_key":")" + strHex(validator) +
            R"(","manifest":")" + base64Encode(validatorManifest) + "\"}]}";
        return List{
            .manifest = base64Encode(makeManifestString(publisher, publisherSigning, 1)),
            .blob = base64Encode(data),
            .signature =
                strHex(sign(publisherSigning.first, publisherSigning.second, makeSlice(data))),
        };
    }

    static ListDisposition
    apply(ValidatorList& validators, Rules const& rules, List const& list)
    {
        return validators
            .applyLists(
                rules,
                list.manifest,
                1,
                {{.blob = list.blob, .signature = list.signature, .manifest = {}}},
                "test://falcon")
            .bestDisposition();
    }

    static TrustChanges
    updateTrusted(jtx::Env& env, ValidatorList& validators, bool quantum, bool falcon)
    {
        return validators.updateTrusted(
            {},
            env.timeKeeper().now(),
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter(),
            quantum,
            true,
            falcon);
    }

    // A Falcon publisher key loads, and its list applies only with QuantumFalcon: its manifest has
    // Falcon keys.
    void
    testFalconPublisher()
    {
        testcase("ValidatorList, a Falcon publisher");
        jtx::Env env{*this};
        auto const publisher = randomKeyPair(KeyType::Falcon);
        auto const publisherSigning = randomKeyPair(KeyType::Falcon);
        auto const validator = randomKeyPair(KeyType::Secp256k1);
        auto const list = makeList(
            env,
            publisher,
            publisherSigning,
            validator.first,
            makeManifestString(validator, randomKeyPair(KeyType::Secp256k1), 1));
        Presets const withoutFalcon{featureQuantum, featureQuantumUOV, featureOnChainManifests};
        Presets const withFalcon{
            featureQuantum, featureQuantumUOV, featureOnChainManifests, featureQuantumFalcon};
        for (bool const falcon : {false, true})
        {
            ManifestCache manifests;
            ValidatorList validators{
                manifests,
                manifests,
                env.timeKeeper(),
                env.app().config().legacy("database_path"),
                env.journal};
            BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
            auto const disposition =
                apply(validators, Rules{falcon ? withFalcon : withoutFalcon}, list);
            BEAST_EXPECTS(
                disposition == (falcon ? ListDisposition::Accepted : ListDisposition::Invalid),
                to_string(disposition));
            BEAST_EXPECT(validators.listed(validator.first) == falcon);
        }
    }

    // A listed Falcon validator key and its manifest are left out without QuantumFalcon. The first
    // updateTrusted round with it re-parses the stored list, so the key is listed and trusted and
    // its manifest applied. A Dilithium key stays out with QuantumFalcon and without Quantum.
    void
    testListedValidator()
    {
        jtx::Env env{*this};
        struct Case
        {
            char const* what;
            KeyType type;
            Presets presets;
            bool quantum;
        };
        for (auto const& c : {
                 Case{
                     .what = "a listed Falcon validator",
                     .type = KeyType::Falcon,
                     .presets = {featureQuantum, featureQuantumUOV, featureOnChainManifests},
                     .quantum = true},
                 Case{
                     .what = "a listed Dilithium validator without Quantum",
                     .type = KeyType::Dilithium,
                     .presets = {featureQuantumFalcon, featureQuantumUOV, featureOnChainManifests},
                     .quantum = false},
             })
        {
            testcase << "ValidatorList, " << c.what;
            bool const isFalcon = c.type == KeyType::Falcon;
            auto const publisher = randomKeyPair(KeyType::Secp256k1);
            auto const publisherSigning = randomKeyPair(KeyType::Secp256k1);
            auto const validator = randomKeyPair(c.type);
            auto const signing = randomKeyPair(c.type);
            auto const list = makeList(
                env,
                publisher,
                publisherSigning,
                validator.first,
                makeManifestString(validator, signing, 1));

            ManifestCache manifests;
            ValidatorList validators{
                manifests,
                manifests,
                env.timeKeeper(),
                env.app().config().legacy("database_path"),
                env.journal};
            BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
            BEAST_EXPECT(apply(validators, Rules{c.presets}, list) == ListDisposition::Accepted);
            BEAST_EXPECT(!validators.listed(validator.first));
            // With no manifest applied, the signing key is the master key.
            BEAST_EXPECT(manifests.getSigningKey(validator.first) == validator.first);

            // A round without the key's amendment changes nothing.
            std::ignore = updateTrusted(env, validators, c.quantum, !isFalcon);
            BEAST_EXPECT(!validators.listed(validator.first));
            if (!isFalcon)
                continue;

            auto const changes = updateTrusted(env, validators, true, true);
            BEAST_EXPECT(validators.listed(validator.first));
            BEAST_EXPECT(validators.trusted(validator.first));
            BEAST_EXPECT(changes.added.contains(calcNodeID(validator.first)));
            BEAST_EXPECT(manifests.getSigningKey(validator.first) == signing.first);
        }
    }

    // With QuantumFalcon and neither Quantum nor QuantumUOV, a Falcon publisher manifest and a
    // listed Falcon validator manifest are held to the Falcon bound, which they fit, not to the
    // bound of a secp256k1 or Ed25519 manifest.
    void
    testFalconOnlyRules()
    {
        testcase("ValidatorList, QuantumFalcon without Quantum or QuantumUOV");
        jtx::Env env{*this};
        auto const publisher = randomKeyPair(KeyType::Falcon);
        auto const publisherSigning = randomKeyPair(KeyType::Falcon);
        auto const validator = randomKeyPair(KeyType::Falcon);
        auto const signing = randomKeyPair(KeyType::Falcon);
        auto const list = makeList(
            env,
            publisher,
            publisherSigning,
            validator.first,
            makeManifestString(validator, signing, 1));

        ManifestCache manifests;
        ValidatorList validators{
            manifests,
            manifests,
            env.timeKeeper(),
            env.app().config().legacy("database_path"),
            env.journal};
        BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
        auto const disposition = apply(validators, Rules{Presets{featureQuantumFalcon}}, list);
        BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
        BEAST_EXPECT(validators.listed(validator.first));
        BEAST_EXPECT(manifests.getSigningKey(validator.first) == signing.first);
    }

    // Every amendment a key gate reads, and featureQuantumMLDSA65.
    static Presets
    everyKeyAmendment()
    {
        return Presets{
            featureQuantum,
            featureQuantumUOV,
            featureQuantumFalcon,
            featureQuantumShrincs,
            featureQuantumSphincs,
            featureQuantumMLDSA65,
            featureOnChainManifests};
    }

    // A manifest with an ML-DSA-65 master or signing key does not deserialize, though its
    // signatures verify, and validatorKeysEnabled and manifestKeysEnabled refuse its keys with
    // every amendment.
    void
    testMLDSA65ManifestKeys()
    {
        testcase("Manifest keys, ML-DSA-65");
        auto const secp = randomKeyPair(KeyType::Secp256k1);
        auto const secpSigning = randomKeyPair(KeyType::Secp256k1);
        auto const mldsa = randomKeyPair(KeyType::MLDSA65);
        auto const mldsaSigning = randomKeyPair(KeyType::MLDSA65);
        auto const dilithiumSigning = randomKeyPair(KeyType::Dilithium);
        auto const presets = everyKeyAmendment();
        Rules const rules{presets};

        struct Case
        {
            char const* what;
            KeyPair const* master;
            KeyPair const* signing;
            bool enabled;
        };
        for (auto const& c : {
                 Case{
                     .what = "secp256k1 over ML-DSA-65",
                     .master = &secp,
                     .signing = &mldsaSigning,
                     .enabled = false},
                 Case{
                     .what = "ML-DSA-65 over secp256k1",
                     .master = &mldsa,
                     .signing = &secpSigning,
                     .enabled = false},
                 Case{
                     .what = "ML-DSA-65 over ML-DSA-65",
                     .master = &mldsa,
                     .signing = &mldsaSigning,
                     .enabled = false},
                 Case{
                     .what = "secp256k1 over Dilithium",
                     .master = &secp,
                     .signing = &dilithiumSigning,
                     .enabled = true},
             })
        {
            auto const serialized = makeManifestString(*c.master, *c.signing, 1);
            BEAST_EXPECTS(deserializeManifest(serialized).has_value() == c.enabled, c.what);

            // The manifest that deserializeManifest refuses to make.
            Manifest const m{serialized, c.master->first, c.signing->first, 1, {}};
            BEAST_EXPECTS(m.verify(), c.what);
            BEAST_EXPECTS(validatorKeysEnabled(m, rules) == c.enabled, c.what);
            BEAST_EXPECTS(
                manifestKeysEnabled(m, true, true, true, true, true) == c.enabled, c.what);
        }

        // A revocation of an ML-DSA-65 master key does not deserialize.
        STObject revocation(sfGeneric);
        revocation[sfSequence] = std::numeric_limits<std::uint32_t>::max();
        revocation[sfPublicKey] = mldsa.first;
        sign(revocation, HashPrefix::Manifest, KeyType::MLDSA65, mldsa.second, sfMasterSignature);
        BEAST_EXPECT(verify(revocation, HashPrefix::Manifest, mldsa.first, sfMasterSignature));
        Serializer s;
        revocation.add(s);
        BEAST_EXPECT(
            !deserializeManifest(std::string(static_cast<char const*>(s.data()), s.size())));
    }

    // The submit RPC makes no SetManifest for a manifest with an ML-DSA-65 master or signing key,
    // with every amendment and without QuantumMLDSA65: the manifest does not deserialize.
    void
    testMLDSA65SetManifest()
    {
        using namespace jtx;
        auto const all = testableAmendments();
        struct Case
        {
            char const* what;
            FeatureBitset features;
            KeyType master;
            KeyType signing;
        };
        for (auto const& c : {
                 Case{
                     .what = "an ML-DSA-65 signing key",
                     .features = all,
                     .master = KeyType::Secp256k1,
                     .signing = KeyType::MLDSA65},
                 Case{
                     .what = "an ML-DSA-65 master key",
                     .features = all,
                     .master = KeyType::MLDSA65,
                     .signing = KeyType::Secp256k1},
                 Case{
                     .what = "an ML-DSA-65 signing key without QuantumMLDSA65",
                     .features = all - featureQuantumMLDSA65,
                     .master = KeyType::Secp256k1,
                     .signing = KeyType::MLDSA65},
             })
        {
            testcase << "SetManifest, " << c.what;
            Env env{*this, envconfig(manifestConfig), c.features};
            auto const master = randomKeyPair(c.master);
            env.fund(XRP(1000), noripple(Account{"master", calcAccountID(master.first)}));
            env.close();

            auto const result =
                submitManifest(env, makeManifestString(master, randomKeyPair(c.signing), 1));
            BEAST_EXPECTS(result[jss::error] == "invalidParams", to_string(result));
            BEAST_EXPECTS(!result.isMember(jss::engine_result), to_string(result));
            env.close();
            BEAST_EXPECT(env.le(keylet::manifest(master.first)) == nullptr);
        }
    }

    // An ML-DSA-65 key is no publisher key, and a list whose publisher manifest has an ML-DSA-65
    // signing key is refused with every amendment.
    void
    testMLDSA65Publisher()
    {
        testcase("ValidatorList, an ML-DSA-65 publisher");
        jtx::Env env{*this};
        auto const presets = everyKeyAmendment();
        auto const publisher = randomKeyPair(KeyType::Secp256k1);
        auto const validator = randomKeyPair(KeyType::Secp256k1);
        auto const list = makeList(
            env,
            publisher,
            randomKeyPair(KeyType::MLDSA65),
            validator.first,
            makeManifestString(validator, randomKeyPair(KeyType::Secp256k1), 1));

        ManifestCache manifests;
        ValidatorList validators{
            manifests,
            manifests,
            env.timeKeeper(),
            env.app().config().legacy("database_path"),
            env.journal};
        BEAST_EXPECT(!validators.load({}, {}, {strHex(randomKeyPair(KeyType::MLDSA65).first)}));
        BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
        auto const disposition = apply(validators, Rules{presets}, list);
        BEAST_EXPECTS(disposition == ListDisposition::Invalid, to_string(disposition));
        BEAST_EXPECT(!validators.listed(validator.first));
    }

    // A listed ML-DSA-65 validator key is left out, and the manifest of a listed secp256k1 key
    // with an ML-DSA-65 signing key is not applied, also after an updateTrusted round with every
    // amendment.
    void
    testMLDSA65ListedValidator()
    {
        jtx::Env env{*this};
        auto const presets = everyKeyAmendment();
        struct Case
        {
            char const* what;
            KeyType master;
            KeyType signing;
            bool listed;
        };
        for (auto const& c : {
                 Case{
                     .what = "a listed ML-DSA-65 validator",
                     .master = KeyType::MLDSA65,
                     .signing = KeyType::Secp256k1,
                     .listed = false},
                 Case{
                     .what = "a listed validator with an ML-DSA-65 signing key",
                     .master = KeyType::Secp256k1,
                     .signing = KeyType::MLDSA65,
                     .listed = true},
             })
        {
            testcase << "ValidatorList, " << c.what;
            auto const publisher = randomKeyPair(KeyType::Secp256k1);
            auto const validator = randomKeyPair(c.master);
            auto const list = makeList(
                env,
                publisher,
                randomKeyPair(KeyType::Secp256k1),
                validator.first,
                makeManifestString(validator, randomKeyPair(c.signing), 1));

            ManifestCache manifests;
            ValidatorList validators{
                manifests,
                manifests,
                env.timeKeeper(),
                env.app().config().legacy("database_path"),
                env.journal};
            BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
            BEAST_EXPECT(apply(validators, Rules{presets}, list) == ListDisposition::Accepted);
            std::ignore = validators.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                true,
                true,
                true,
                true,
                true);
            BEAST_EXPECT(validators.listed(validator.first) == c.listed);
            // With no manifest applied, the signing key is the master key.
            BEAST_EXPECT(manifests.getSigningKey(validator.first) == validator.first);
        }
    }

public:
    void
    run() override
    {
        testManifestKeys();
        testSetManifest();
        testManifestLookup();
        testFalconPublisher();
        testListedValidator();
        testFalconOnlyRules();
        testMLDSA65ManifestKeys();
        testMLDSA65SetManifest();
        testMLDSA65Publisher();
        testMLDSA65ListedValidator();
    }
};

BEAST_DEFINE_TESTSUITE(FalconValidatorGates, app, xrpl);

}  // namespace xrpl::test
