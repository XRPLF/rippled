#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TrustedPublisherServer.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/regkey.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Message.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace xrpl::test {

// The rules where Quantum (Dilithium keys) and QuantumUOV (uov keys) meet, in each of the four
// states of the two amendments, and a chain that moves from Dilithium keys to uov keys in one Env.
class QuantumUOV_test : public beast::unit_test::Suite
{
    struct State
    {
        bool quantum;
        bool uov;
    };

    static constexpr std::array<State, 4> kStates{
        State{.quantum = false, .uov = false},
        State{.quantum = true, .uov = false},
        State{.quantum = false, .uov = true},
        State{.quantum = true, .uov = true},
    };

    static FeatureBitset
    features(State s)
    {
        auto f = jtx::testableAmendments();
        if (!s.quantum)
            f = f - featureQuantum;
        if (!s.uov)
            f = f - featureQuantumUOV;
        return f;
    }

    static std::string
    name(State s)
    {
        if (s.quantum && s.uov)
            return "QU";
        if (s.quantum)
            return "Q";
        if (s.uov)
            return "U";
        return "N";
    }

    // A PQKeySet by `account` that publishes the key form of its uov key, signed by that key.
    static json::Value
    publishOwnKey(jtx::Account const& account)
    {
        auto const form = pq::publicKeyFromSeed(
            pq::KeyType::UovIp, Slice(account.sk().data(), account.sk().size()));
        json::Value jv;
        jv[jss::TransactionType] = jss::PQKeySet;
        jv[jss::Account] = account.human();
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) a seed always gives a key form
        jv[sfPQPublicKey.jsonName] = strHex(*form);
        return jv;
    }

    // The fee of a PQKeySet that publishes a key form: one drop per byte above the base fee.
    static jtx::Fee
    publishFee(jtx::Env const& env)
    {
        return jtx::Fee{
            env.current()->fees().base +
            XRPAmount{static_cast<std::int64_t>(pq::publicKeyBytes(pq::KeyType::UovIp) + 2)}};
    }

    void
    testTransactionKeys()
    {
        using namespace jtx;
        for (auto const s : kStates)
        {
            testcase << "Key types accepted in transactions, " << name(s);
            Env env{*this, features(s)};
            Account const dilithium{"dilithium", KeyType::Dilithium};
            Account const uov{"uov", KeyType::UOV};
            Account const bob{"bob"};
            env.fund(XRP(10'000), noripple(dilithium), noripple(uov), bob);
            env.close();

            // A Dilithium key signs with Quantum.
            env(pay(dilithium, bob, XRP(10)), Ter(std::ignore));
            env.close();
            env.require(Balance(bob, s.quantum ? XRP(10'010) : XRP(10'000)));

            // A uov key, by its account reference, signs with QuantumUOV: first the PQKeySet
            // that publishes it, then a payment.
            env(publishOwnKey(uov), publishFee(env), Ter(std::ignore));
            env.close();
            BEAST_EXPECT((env.le(keylet::pqPublicKey(uov.id())) != nullptr) == s.uov);
            env(pay(uov, bob, XRP(10)), Ter(std::ignore));
            env.close();
            auto const expected =
                XRP(10'000) + (s.quantum ? XRP(10) : XRP(0)) + (s.uov ? XRP(10) : XRP(0));
            env.require(Balance(bob, expected));
        }
    }

    // The keys of a validator or publisher manifest, by master and signing key type.
    void
    testManifestKeys()
    {
        using namespace jtx;
        auto const secp = randomKeyPair(KeyType::Secp256k1);
        auto const ed = randomKeyPair(KeyType::Ed25519);
        auto const dilithium = randomKeyPair(KeyType::Dilithium);
        auto const dilithiumSigning = randomKeyPair(KeyType::Dilithium);
        auto const secpSigning = randomKeyPair(KeyType::Secp256k1);
        auto const uovMaster = randomUOVValidatorKey();
        auto const uovSigning = randomUOVValidatorKey();

        auto const classical = [](std::pair<PublicKey, SecretKey> const& master,
                                  std::pair<PublicKey, SecretKey> const& signing) {
            return base64Decode(
                TrustedPublisherServer::makeManifestString(
                    master.first, master.second, signing.first, signing.second, 1));
        };

        enum class Kind { Classical, Dilithium, Uov };
        struct Case
        {
            char const* what;
            std::string manifest;
            Kind master;
            Kind signing;
        };
        std::array const cases{
            Case{
                .what = "secp256k1 over secp256k1",
                .manifest = classical(secp, secpSigning),
                .master = Kind::Classical,
                .signing = Kind::Classical,
            },
            Case{
                .what = "Ed25519 over secp256k1",
                .manifest = classical(ed, secpSigning),
                .master = Kind::Classical,
                .signing = Kind::Classical,
            },
            Case{
                .what = "secp256k1 over Dilithium",
                .manifest = classical(secp, dilithiumSigning),
                .master = Kind::Classical,
                .signing = Kind::Dilithium,
            },
            Case{
                .what = "secp256k1 over uov",
                .manifest = uovValidatorManifest(secp, uovSigning, 1),
                .master = Kind::Classical,
                .signing = Kind::Uov,
            },
            Case{
                .what = "Dilithium over secp256k1",
                .manifest = classical(dilithium, secpSigning),
                .master = Kind::Dilithium,
                .signing = Kind::Classical,
            },
            Case{
                .what = "Dilithium over Dilithium",
                .manifest = classical(dilithium, dilithiumSigning),
                .master = Kind::Dilithium,
                .signing = Kind::Dilithium,
            },
            Case{
                .what = "Dilithium over uov",
                .manifest = uovValidatorManifest(dilithium, uovSigning, 1),
                .master = Kind::Dilithium,
                .signing = Kind::Uov,
            },
            Case{
                .what = "uov over secp256k1",
                .manifest = uovMasterManifest(uovMaster, secpSigning, 1),
                .master = Kind::Uov,
                .signing = Kind::Classical,
            },
            Case{
                .what = "uov over Dilithium",
                .manifest = uovMasterManifest(uovMaster, dilithiumSigning, 1),
                .master = Kind::Uov,
                .signing = Kind::Dilithium,
            },
            Case{
                .what = "uov over uov",
                .manifest = uovMasterManifest(uovMaster, uovSigning, 1),
                .master = Kind::Uov,
                .signing = Kind::Uov,
            },
        };

        for (auto const s : kStates)
        {
            testcase << "Validator and publisher manifest keys, " << name(s);
            Env const env{*this, features(s)};
            Rules const& rules = env.current()->rules();

            auto const enabled = [s](Kind k) {
                return k == Kind::Classical || (k == Kind::Dilithium && s.quantum) ||
                    (k == Kind::Uov && s.uov);
            };
            for (auto const& c : cases)
            {
                // A uov master signs only for a uov signing key; every other master signs for
                // any key type the rules accept.
                bool const expected = enabled(c.master) && enabled(c.signing) &&
                    (c.master != Kind::Uov || c.signing == Kind::Uov);
                auto const m = deserializeManifest(c.manifest);
                if (!BEAST_EXPECTS(m && m->verify(), c.what))
                    continue;
                BEAST_EXPECTS(validatorKeysEnabled(*m, rules) == expected, c.what);
            }

            // The master keys a list or a configuration names.
            BEAST_EXPECT(isKeyAllowed(secp.first, KeyRole::ValidatorMaster, rules));
            BEAST_EXPECT(isKeyAllowed(ed.first, KeyRole::ValidatorMaster, rules));
            BEAST_EXPECT(
                isKeyAllowed(dilithium.first, KeyRole::ValidatorMaster, rules) == s.quantum);
            BEAST_EXPECT(
                isKeyAllowed(uovMaster.reference, KeyRole::ValidatorMaster, rules) == s.uov);
            auto const accountReference =
                pq::makeReference(pq::calcAccountID(makeSlice(uovMaster.keyForm)));
            BEAST_EXPECT(
                !isKeyAllowed(makeSlice(accountReference), KeyRole::ValidatorMaster, rules));
        }
    }

    void
    testManifestBounds()
    {
        // The largest manifest with keys of the algorithms that need no amendment, and with
        // dilithium keys (Manifest.h, maxManifestBytes).
        constexpr std::size_t kMaxClassicalManifestBytes = 358;
        constexpr std::size_t kMaxDilithiumManifestBytes = 7616;
        for (auto const s : kStates)
        {
            testcase << "Manifest bounds, " << name(s);
            jtx::Env const env{*this, features(s)};
            Rules const& rules = env.current()->rules();

            // A manifest of the algorithms the rules enable.
            std::size_t bound = kMaxClassicalManifestBytes;
            if (s.uov)
            {
                bound = kMaxManifestBytes;
            }
            else if (s.quantum)
            {
                bound = kMaxDilithiumManifestBytes;
            }
            auto const enabled = EnabledAlgorithms{rules};
            BEAST_EXPECTS(
                maxManifestBytes(enabled) == bound, std::to_string(maxManifestBytes(enabled)));
        }
        BEAST_EXPECT(maxManifestBytes(EnabledAlgorithms::alwaysEnabled()) == 358);
        BEAST_EXPECT(maxManifestBytes(EnabledAlgorithms::compiled()) == kMaxManifestBytes);
        BEAST_EXPECT(kMaxManifestBytes == 96000);
    }

    void
    testTMManifestsBound()
    {
        for (auto const s : kStates)
        {
            testcase << "TMManifests receive bound, " << name(s);
            jtx::Env const env{*this, features(s)};
            auto const perManifest = maxManifestBytes(EnabledAlgorithms{env.current()->rules()});
            // One message holds the largest manifest. Without uov keys it also holds the default
            // counts of manifests; with them a sender splits its manifests over messages.
            BEAST_EXPECT(perManifest + kManifestFramingBytes <= kMaxManifestsMessageBytes);
            if (!s.uov)
            {
                BEAST_EXPECT(
                    (kMaxTrustedCount + kMaxUntrustedCount) *
                        (perManifest + kManifestFramingBytes) <=
                    kMaxManifestsMessageBytes);
            }
        }
    }

    // A cluster peer is known by its node key, which stands in for no Dilithium signature.
    void
    testClusterDilithium()
    {
        using namespace jtx;
        for (auto const s : kStates)
        {
            if (!s.quantum)
                continue;
            testcase << "A cluster peer's Dilithium signatures are checked, " << name(s);
            auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
            auto const validator = randomKeyPair(KeyType::Dilithium);
            // The first round builds on a ledger with no amendments, which trusts no Dilithium
            // key: a secp256k1 validator keeps the UNL from blocking it.
            auto const classical = randomKeyPair(KeyType::Secp256k1).first;
            Env env{
                *this,
                envconfig([&](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kClusterNodes)
                        .append(toBase58(TokenType::NodePublic, nodeKey));
                    cfg->section(Sections::kValidators)
                        .append(toBase58(TokenType::NodePublic, validator.first));
                    cfg->section(Sections::kValidators)
                        .append(toBase58(TokenType::NodePublic, classical));
                    return cfg;
                }),
                features(s)};
            Account const alice{"alice", KeyType::Dilithium};
            env.fund(XRP(10'000), noripple(alice));
            env.close();
            BEAST_EXPECT(env.app().getValidators().trusted(validator.first));

            auto const peer = makeCapturePeer(env, nodeKey);
            BEAST_EXPECT(peer->cluster());
            auto const invalidSignatureCharged = [&peer] {
                return std::ranges::any_of(peer->charges(), [](auto const& c) {
                    return c == resource::kFeeInvalidSignature;
                });
            };

            // A proposal in the name of a trusted Dilithium validator with a forged signature.
            {
                UInt256 const proposeHash{1};
                UInt256 const prevLedger{2};
                NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
                RCLCxPeerPos::Proposal const proposal{
                    prevLedger, 0, proposeHash, closeTime, closeTime, calcNodeID(validator.first)};
                auto sig = signDigest(validator.first, validator.second, proposal.signingHash());
                sig.data()[0] ^= 0xFF;
                auto const m = std::make_shared<protocol::TMProposeSet>();
                m->set_proposeseq(0);
                m->set_currenttxhash(proposeHash.data(), proposeHash.size());
                m->set_previousledger(prevLedger.data(), prevLedger.size());
                m->set_nodepubkey(validator.first.data(), validator.first.size());
                m->set_closetime(closeTime.time_since_epoch().count());
                m->set_signature(sig.data(), sig.size());
                peer->onMessage(m);
                env.app().getJobQueue().rendezvous();
                BEAST_EXPECT(invalidSignatureCharged());
            }

            // A transaction signed by a Dilithium key with a forged signature, on a server that
            // is not a validator.
            {
                auto const seq = env.seq(alice);
                STObject forged = *env.jt(noop(alice)).stx;
                auto sig = forged.getFieldVL(sfTxnSignature);
                sig[0] ^= 0xFF;
                forged.setFieldVL(sfTxnSignature, sig);
                Serializer ser;
                forged.add(ser);
                auto const message = std::make_shared<protocol::TMTransaction>();
                message->set_rawtransaction(ser.data(), ser.size());
                message->set_status(protocol::tsNEW);
                auto const charged = peer->charges().size();
                peer->onMessage(message);
                env.app().getJobQueue().rendezvous();
                env.close();
                BEAST_EXPECT(env.seq(alice) == seq);
                BEAST_EXPECT(peer->charges().size() > charged);
            }
        }
    }

    // A transaction refused only because Quantum is disabled is not marked BAD: it applies once
    // Quantum is enabled, as one with a uov reference does once QuantumUOV is.
    void
    testDilithiumVerdictBeforeQuantum()
    {
        testcase("A Dilithium transaction refused before Quantum is not BAD after it");
        using namespace jtx;

        Env env{*this, jtx::testableAmendments() - featureQuantum};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const dilithium{"dilithium", KeyType::Dilithium};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(alice, dilithium));
        env.close();

        auto const seq = env.seq(alice);
        auto const submitted = env.jt(pay(alice, bob, XRP(1)), Sig(dilithium), Seq(seq + 1));
        auto const relayed = env.jt(pay(alice, bob, XRP(2)), Sig(dilithium), Seq(seq + 2));
        auto const blobOf = [](JTx const& jt) {
            Serializer s;
            jt.stx->add(s);
            return s;
        };
        auto const submit = [&](JTx const& jt) {
            return env.rpc("submit", strHex(blobOf(jt).slice()))[jss::result];
        };

        auto const before = submit(submitted);
        BEAST_EXPECTS(before[jss::engine_result] != "tesSUCCESS", to_string(before));

        auto const peer = makeCapturePeer(env);
        auto const message = std::make_shared<protocol::TMTransaction>();
        auto const relayedBlob = blobOf(relayed);
        message->set_rawtransaction(relayedBlob.data(), relayedBlob.size());
        message->set_status(protocol::tsNEW);
        peer->onMessage(message);
        env.app().getJobQueue().rendezvous();

        auto& router = env.app().getHashRouter();
        for (auto const& [what, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            BEAST_EXPECTS(
                !any(router.getFlags(jt->stx->getTransactionID()) & HashRouterFlags::BAD), what);
        }

        env.enableFeature(featureQuantum);
        env.close();
        env(noop(alice), Sig(alice));
        env.close();
        for (auto const& [what, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            auto const after = submit(*jt);
            BEAST_EXPECTS(
                after[jss::engine_result] == "tesSUCCESS",
                std::string(what) + " " + after[jss::engine_result].asString());
        }
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    // A chain with Quantum enabled, Dilithium-signed transactions and a trusted Dilithium
    // validator moves to uov keys once QuantumUOV is enabled, in the same Env: the jtx form of
    // alphanet keeping its chain.
    void
    testReplay()
    {
        testcase("A Quantum chain enables QuantumUOV and moves to uov keys");
        using namespace jtx;

        auto const validator = randomKeyPair(KeyType::Dilithium);
        auto const validatorSigning = randomKeyPair(KeyType::Dilithium);
        // The first round builds on a ledger with no amendments, which trusts no Dilithium key: a
        // secp256k1 validator keeps the UNL from blocking it.
        auto const classical = randomKeyPair(KeyType::Secp256k1).first;
        Env env{
            *this,
            envconfig([&validator, &classical](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, validator.first));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, classical));
                return cfg;
            }),
            jtx::testableAmendments() - featureQuantumUOV};
        BEAST_EXPECT(env.enabled(featureQuantum));
        BEAST_EXPECT(!env.enabled(featureQuantumUOV));

        auto const applyManifest = [&env](std::string const& serialized) {
            auto m = deserializeManifest(serialized);
            if (!m)
                return ManifestDisposition::Invalid;
            if (!validatorKeysEnabled(*m, env.app().getLedgerMaster().getValidatedRules()))
                return ManifestDisposition::Invalid;
            return env.app().getValidatorManifests().applyManifest(
                std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        };

        // History under Quantum: a Dilithium validator manifest and Dilithium-signed payments.
        BEAST_EXPECT(
            applyManifest(base64Decode(
                TrustedPublisherServer::makeManifestString(
                    validator.first,
                    validator.second,
                    validatorSigning.first,
                    validatorSigning.second,
                    1))) == ManifestDisposition::Accepted);
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(10'000), noripple(alice), bob);
        env.close();
        env(pay(alice, bob, XRP(10)));
        env.close();
        env.require(Balance(bob, XRP(10'010)));
        BEAST_EXPECT(env.app().getValidators().trusted(validator.first));
        BEAST_EXPECT(
            env.app().getValidators().getTrustedKey(validatorSigning.first) == validator.first);

        // Before QuantumUOV, a uov key is refused.
        Account const carol{"carol", KeyType::UOV};
        env.fund(XRP(10'000), noripple(carol));
        env.close();
        env(publishOwnKey(carol), publishFee(env), Ter(std::ignore));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(carol.id())));
        auto const uovSigning = randomUOVValidatorKey();
        BEAST_EXPECT(
            applyManifest(uovValidatorManifest(validator, uovSigning, 2)) ==
            ManifestDisposition::Invalid);

        // QuantumUOV is enabled on the same chain.
        env.enableFeature(featureQuantumUOV);
        env.close();
        env.close();
        BEAST_EXPECT(env.enabled(featureQuantum));
        BEAST_EXPECT(env.enabled(featureQuantumUOV));

        // The Dilithium history still holds: the Dilithium key signs as before.
        env(pay(alice, bob, XRP(10)));
        env.close();
        env.require(Balance(bob, XRP(10'020)));

        // A uov account publishes its key and pays with it.
        env(publishOwnKey(carol), publishFee(env));
        env.close();
        env(pay(carol, bob, XRP(10)));
        env.close();
        env.require(Balance(bob, XRP(10'030)));

        // The Dilithium account names a uov key as its regular key and pays with it.
        Account const regular{"regular", KeyType::UOV};
        env.fund(XRP(1'000), noripple(regular));
        env.close();
        env(publishOwnKey(regular), publishFee(env));
        env(regkey(alice, regular));
        env.close();
        env(pay(alice, bob, XRP(10)), Sig(regular));
        env.close();
        env.require(Balance(bob, XRP(10'040)));

        // The Dilithium validator moves its signing key to uov and stays trusted.
        BEAST_EXPECT(
            applyManifest(uovValidatorManifest(validator, uovSigning, 2)) ==
            ManifestDisposition::Accepted);
        env.close();
        BEAST_EXPECT(env.app().getValidators().trusted(validator.first));
        BEAST_EXPECT(
            env.app().getValidators().getTrustedKey(uovSigning.reference) == validator.first);
    }

public:
    void
    run() override
    {
        testTransactionKeys();
        testManifestKeys();
        testManifestBounds();
        testTMManifestsBound();
        testClusterDilithium();
        testDilithiumVerdictBeforeQuantum();
        testReplay();
    }
};

BEAST_DEFINE_TESTSUITE(QuantumUOV, app, xrpl);

}  // namespace xrpl::test
