#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/batch.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/rpc.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ticket.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/Wallet.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

// Once featureQuantumSunset is enabled, no signature object of a transaction signs with a
// secp256k1 or an ed25519 key. Keys that are not account signatures do not change.
class QuantumSunset_test : public beast::unit_test::Suite
{
    // The text that the submit handler returns for a transaction the amendment refuses.
    static constexpr char const* kRetired =
        "fails local checks: Key type retired by QuantumSunset.";

    // The accounts of each case: two classical, three post-quantum (ML-DSA-44).
    struct Accounts
    {
        jtx::Account alice{"alice"};
        jtx::Account ed{"ed", KeyType::Ed25519};
        jtx::Account bob{"bob", KeyType::Dilithium};
        jtx::Account carol{"carol", KeyType::Dilithium};
        jtx::Account dave{"dave", KeyType::Dilithium};
    };

    // An Env without the amendment, with each account funded. The amendment retires the key of
    // the master account, so no case funds an account after it enables the amendment.
    static Accounts
    fund(jtx::Env& env)
    {
        using namespace jtx;
        Accounts a;
        env.fund(XRP(10'000), a.alice, a.ed, noripple(a.bob), noripple(a.carol), noripple(a.dave));
        env.close();
        return a;
    }

    static void
    enableSunset(jtx::Env& env)
    {
        env.enableFeature(featureQuantumSunset);
        env.close();
    }

    // One transaction for each signature object, with the key of `signer` in that object and
    // a post-quantum key in each other one. The first entry signs with `signer` alone.
    static std::vector<std::pair<std::string, jtx::JTx>>
    eachRole(jtx::Env& env, Accounts const& a, jtx::Account const& signer)
    {
        using namespace jtx;
        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        auto const seq = env.seq(a.bob);
        std::vector<std::pair<std::string, JTx>> roles;
        roles.emplace_back("SigningPubKey", env.jt(noop(signer)));
        roles.emplace_back("Signers", env.jt(noop(a.bob), Msig(signer)));
        roles.emplace_back(
            "CounterpartySignature",
            env.jt(
                loan::set(a.bob, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, signer)));
        roles.emplace_back(
            "CounterpartySignature Signers",
            env.jt(
                loan::set(a.bob, UInt256{1}, Number{100}), Msig(sfCounterpartySignature, signer)));
        roles.emplace_back(
            "SponsorSignature",
            env.jt(
                noop(a.bob), sponsor::As(signer, spfSponsorFee), Sig(sfSponsorSignature, signer)));
        roles.emplace_back(
            "SponsorSignature Signers",
            env.jt(
                noop(a.bob),
                sponsor::As(a.carol, spfSponsorFee),
                Msig(sfSponsorSignature, signer)));
        roles.emplace_back(
            "BatchSigners",
            env.jt(
                batch::outer(a.bob, seq, batchFee, tfAllOrNothing),
                batch::Inner(pay(a.bob, a.carol, XRP(1)), seq + 1),
                batch::Inner(pay(signer, a.carol, XRP(1)), env.seq(signer)),
                batch::Sig(signer)));
        roles.emplace_back(
            "BatchSigners Signers",
            env.jt(
                batch::outer(a.bob, seq, batchFee, tfAllOrNothing),
                batch::Inner(pay(a.bob, a.carol, XRP(1)), seq + 1),
                batch::Inner(pay(a.dave, a.carol, XRP(1)), env.seq(a.dave)),
                batch::Msig(a.dave, {signer})));
        return roles;
    }

    void
    testGateReadsEachSignatureObject()
    {
        using namespace jtx;
        testcase("sunsetGatesSignature reads every signature object");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);

        // Signed while the amendment is off: the rules are an argument of the functions under
        // test, so one set of transactions serves both sides.
        auto const classical = eachRole(env, a, a.alice);
        auto const ed25519 = eachRole(env, a, a.ed);
        auto const postQuantum = eachRole(env, a, a.dave);
        // Rules reads the amendments of the Config by reference, so the rules without the
        // amendment hold a copy of that set.
        auto const before = env.app().config().features;
        Rules const off{before};
        enableSunset(env);
        Rules const on = env.current()->rules();
        BEAST_EXPECT(!off.enabled(featureQuantumSunset) && on.enabled(featureQuantumSunset));

        auto const engine = [&env](JTx const& jt, Rules const& rules) {
            return preflight(env.app(), rules, *jt.stx, TapNone, env.journal).ter;
        };
        for (auto const* roles : {&classical, &ed25519})
        {
            for (auto const& [role, jt] : *roles)
            {
                if (!BEAST_EXPECTS(jt.stx, role))
                    continue;
                BEAST_EXPECTS(sunsetGatesSignature(*jt.stx, on), role);
                BEAST_EXPECTS(!sunsetGatesSignature(*jt.stx, off), role);
                // One engine result for each role, and none of it without the amendment.
                BEAST_EXPECTS(
                    engine(jt, on) == tefKEY_RETIRED, role + ": " + transToken(engine(jt, on)));
                BEAST_EXPECTS(
                    engine(jt, off) != tefKEY_RETIRED, role + ": " + transToken(engine(jt, off)));
                BEAST_EXPECTS(!sigBadIsFinal(*jt.stx, on), role);
            }
        }
        for (auto const& [role, jt] : postQuantum)
        {
            if (!BEAST_EXPECTS(jt.stx, role))
                continue;
            BEAST_EXPECTS(!sunsetGatesSignature(*jt.stx, on), role);
            // The amendment changes no result of a transaction with post-quantum keys only.
            BEAST_EXPECTS(
                engine(jt, on) == engine(jt, off),
                role + ": " + transToken(engine(jt, on)) + " and " + transToken(engine(jt, off)));
        }
    }

    void
    testSubmit()
    {
        using namespace jtx;
        testcase("submit before and after the activation");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        env(signers(a.carol, 1, {{a.alice, 1}, {a.dave, 1}}));
        env.close();
        auto const multiFee = Fee(2 * env.current()->fees().base);

        // Without the amendment each classical role signs as before.
        env(pay(a.alice, a.bob, XRP(10)));
        env(pay(a.ed, a.bob, XRP(10)));
        env(noop(a.carol), Msig(a.alice), multiFee);
        env.close();
        env.require(Balance(a.bob, XRP(10'020)));

        enableSunset(env);

        env(pay(a.alice, a.bob, XRP(10)), Rpc("invalidTransaction", kRetired));
        env(pay(a.ed, a.bob, XRP(10)), Rpc("invalidTransaction", kRetired));
        env(noop(a.carol), Msig(a.alice), multiFee, Rpc("invalidTransaction", kRetired));
        env.close();
        env.require(Balance(a.bob, XRP(10'020)));

        // An ML-DSA-44 key signs in each of the same roles.
        auto const seq = env.seq(a.carol);
        auto const aliceBefore = env.balance(a.alice);
        env(pay(a.bob, a.alice, XRP(10)));
        env(noop(a.carol), Msig(a.dave), multiFee);
        env.close();
        env.require(Balance(a.alice, aliceBefore + XRP(10)));
        BEAST_EXPECTS(env.seq(a.carol) == seq + 1, std::to_string(env.seq(a.carol)));

        // sign is outside consensus: it still returns a classical signature, and submit
        // refuses the signed transaction.
        json::Value request;
        request[jss::secret] = a.alice.name();
        request[jss::tx_json] = pay(a.alice, a.bob, XRP(10));
        auto const signedTx = env.rpc("json", "sign", to_string(request))[jss::result];
        BEAST_EXPECTS(!signedTx.isMember(jss::error), signedTx.toStyledString());
        auto const refused = env.rpc("submit", signedTx[jss::tx_blob].asString())[jss::result];
        BEAST_EXPECTS(
            refused[jss::error] == "invalidTransaction" &&
                refused[jss::error_exception] == kRetired,
            refused.toStyledString());
    }

    void
    testSignedBeforeActivation()
    {
        using namespace jtx;
        testcase("a transaction signed before the activation");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        std::uint32_t const ticketSeq = env.seq(a.alice) + 1;
        env(ticket::create(a.alice, 1));
        env.close();

        // A payment that uses the ticket, signed and judged good before the activation.
        auto const kept = env.jt(pay(a.alice, a.bob, XRP(10)), ticket::Use(ticketSeq));
        if (!BEAST_EXPECT(kept.stx))
            return;
        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        BEAST_EXPECT(
            checkValidity(router, *kept.stx, env.current()->rules(), networkID).first ==
            Validity::Valid);

        enableSunset(env);

        // The verdict cached as good is not read.
        auto const [validity, reason] =
            checkValidity(router, *kept.stx, env.current()->rules(), networkID);
        BEAST_EXPECT(validity == Validity::SigBad);
        BEAST_EXPECTS(reason == "Key type retired by QuantumSunset.", reason);

        auto const result =
            preflight(env.app(), env.current()->rules(), *kept.stx, TapNone, env.journal);
        BEAST_EXPECTS(result.ter == tefKEY_RETIRED, transToken(result.ter));

        Serializer s;
        kept.stx->add(s);
        auto const refused = env.rpc("submit", strHex(s.slice()))[jss::result];
        BEAST_EXPECTS(
            refused[jss::error] == "invalidTransaction" &&
                refused[jss::error_exception] == kRetired,
            refused.toStyledString());
        env.close();
        env.require(Balance(a.bob, XRP(10'000)));
        // The ticket is still there: the transaction entered no ledger.
        BEAST_EXPECT(env.le(keylet::ticket(a.alice.id(), SeqProxy::rawTicket(ticketSeq))));
    }

    void
    testUnsignedTransactions()
    {
        using namespace jtx;
        testcase("a pseudo-transaction and a batch inner transaction");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        enableSunset(env);
        Rules const on = env.current()->rules();

        // A pseudo-transaction has no signing key.
        STTx const pseudo(ttAMENDMENT, [](auto& obj) {
            obj.setAccountID(sfAccount, AccountID());
            obj.setFieldH256(sfAmendment, featureQuantumSunset);
            obj.setFieldU32(sfLedgerSequence, 1);
        });
        BEAST_EXPECT(!sunsetGatesSignature(pseudo, on));
        BEAST_EXPECT(preflight(env.app(), on, pseudo, TapNone, env.journal).ter != tefKEY_RETIRED);

        // Nor has a batch inner transaction: the outer account signs for it.
        auto const seq = env.seq(a.bob);
        env(batch::outer(a.bob, seq, batch::calcBatchFee(env, 0, 2), tfAllOrNothing),
            batch::Inner(pay(a.bob, a.carol, XRP(1)), seq + 1),
            batch::Inner(pay(a.bob, a.carol, XRP(2)), seq + 2));
        env.close();
        env.require(Balance(a.carol, XRP(10'003)));
    }

    // A validator key is not an account signature: a manifest with secp256k1 and ed25519 keys
    // that is stored in the wallet database is applied when it is loaded.
    void
    testStoredManifest()
    {
        testcase("a stored classical manifest still loads");
        jtx::Env const env{*this};
        DatabaseCon::Setup setup;
        setup.dataDir = std::filesystem::temp_directory_path() / "quantum_sunset_manifests";
        std::filesystem::create_directories(setup.dataDir);
        auto dbCon = makeTestWalletDB(setup, "StoredManifest.sqlite", env.journal);

        auto const master = randomKeyPair(KeyType::Ed25519);
        auto const signing = randomKeyPair(KeyType::Secp256k1);
        STObject st(sfGeneric);
        st[sfSequence] = 1;
        st[sfPublicKey] = master.first;
        st[sfSigningPubKey] = signing.first;
        sign(st, HashPrefix::Manifest, KeyType::Secp256k1, signing.second);
        sign(st, HashPrefix::Manifest, KeyType::Ed25519, master.second, sfMasterSignature);
        Serializer s;
        st.add(s);
        auto m = deserializeManifest(std::string(static_cast<char const*>(s.data()), s.size()));
        if (!BEAST_EXPECT(m))
            return;
        ManifestCache stored;
        // clang-tidy does not see that BEAST_EXPECT checks `m`
        // NOLINTBEGIN(bugprone-unchecked-optional-access)
        BEAST_EXPECT(
            stored.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);
        // NOLINTEND(bugprone-unchecked-optional-access)
        stored.save(*dbCon, "ValidatorManifests", [](PublicKey const&) { return true; });

        std::unordered_set<UInt256, beast::Uhash<>> const sunset{featureQuantumSunset};
        ManifestCache loaded;
        loaded.load(*dbCon, "ValidatorManifests", Rules{sunset});
        BEAST_EXPECT(loaded.getSigningKey(master.first) == signing.first);

        dbCon.reset();
        std::filesystem::remove_all(setup.dataDir);
    }

    // A payment channel key is not an account signature: a claim signed by a secp256k1 channel
    // key passes when a post-quantum key signs the transaction.
    void
    testPayChanClaim()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("a classical payment channel claim still passes");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        enableSunset(env);

        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const chan = paychan::channel(a.bob, a.carol, env.seq(a.bob));
        env(paychan::create(a.bob, a.carol, XRP(100), 100s, keys.first));
        env.close();

        Serializer msg;
        serializePayChanAuthorization(msg, chan, XRP(20).value().xrp());
        auto const sig = sign(keys.first, keys.second, msg.slice());
        env(paychan::claim(a.carol, chan, XRP(20), XRP(20), Slice(sig), keys.first));
        env.close();

        auto const sle = env.le(Keylet{ltPAYCHAN, chan});
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECTS((*sle)[sfBalance] == XRP(20), (*sle)[sfBalance].getFullText());
    }

public:
    void
    run() override
    {
        testGateReadsEachSignatureObject();
        testSubmit();
        testSignedBeforeActivation();
        testUnsignedTransactions();
        testStoredManifest();
        testPayChanClaim();
    }
};

BEAST_DEFINE_TESTSUITE(QuantumSunset, app, xrpl);

}  // namespace xrpl::test
