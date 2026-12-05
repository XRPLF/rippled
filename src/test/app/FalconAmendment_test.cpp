#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/rpc.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/account/SetRegularKey.h>

#include <optional>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace xrpl::test {

// Every ledger path that accepts a Falcon key accepts it only while featureQuantumFalcon is
// enabled.
class FalconAmendment_test : public beast::unit_test::Suite
{
    // Exposes Transactor's protected signer checks.
    struct SignerChecks : Transactor
    {
        using Transactor::checkMultiSign;
        using Transactor::checkSign;
    };

    static FeatureBitset
    features(bool falcon)
    {
        auto const all = jtx::testableAmendments();
        return falcon ? all : all - featureQuantumFalcon;
    }

    void
    testPayment()
    {
        using namespace jtx;
        testcase("Falcon-signed Payment");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice", KeyType::Falcon};
            Account const bob{"bob"};
            env.fund(XRP(1000), noripple(alice), bob);
            env.close();

            if (falcon)
            {
                env(pay(alice, bob, XRP(10)));
            }
            else
            {
                env(pay(alice, bob, XRP(10)),
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (falcon ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testMultiSign()
    {
        using namespace jtx;
        testcase("Falcon multisign signer");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice"};
            Account const carol{"carol", KeyType::Falcon};
            env.fund(XRP(1000), alice);
            env.close();
            env(signers(alice, 1, {{carol, 1}}));
            env.close();

            auto const seq = env.seq(alice);
            auto const fee = Fee(2 * env.current()->fees().base);
            if (falcon)
            {
                env(noop(alice), Msig(carol), fee);
            }
            else
            {
                env(noop(alice),
                    Msig(carol),
                    fee,
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.seq(alice) == (falcon ? seq + 1 : seq));
        }
    }

    void
    testBatchSigner()
    {
        using namespace jtx;
        testcase("Falcon batch signer");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol", KeyType::Falcon};
            env.fund(XRP(1000), alice, bob, noripple(carol));
            env.close();

            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const seq = env.seq(alice);
            env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
                batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
                batch::Inner(pay(carol, bob, XRP(1)), env.seq(carol)),
                batch::Sig(carol),
                Ter(std::ignore));
            env.close();
            BEAST_EXPECT(env.balance(bob) == (falcon ? XRP(1002) : XRP(1000)));
        }
    }

    void
    testPayChanCreate()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("PaymentChannelCreate with a Falcon PublicKey");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(1000), alice, bob);
            env.close();

            auto const keys = randomKeyPair(KeyType::Falcon);
            auto const seq = env.seq(alice);
            env(paychan::create(alice, bob, XRP(100), 100s, keys.first),
                Ter(falcon ? TER{tesSUCCESS} : TER{temMALFORMED}));
            env.close();
            auto const chan =
                env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(seq)));
            BEAST_EXPECT(static_cast<bool>(chan) == falcon);
        }
    }

    void
    testPayChanClaim()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("PaymentChannelClaim signed by a Falcon key");

        Env env{*this, features(true)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(1000), alice, bob);
        env.close();

        auto const keys = randomKeyPair(KeyType::Falcon);
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, XRP(100), 100s, keys.first));
        env.close();

        auto const claim = [&](STAmount const& amount) {
            Serializer msg;
            serializePayChanAuthorization(msg, chan, amount.xrp());
            auto const sig = sign(keys.first, keys.second, msg.slice());
            return paychan::claim(bob, chan, amount, amount, Slice(sig), keys.first);
        };
        auto const channelBalance = [&] {
            auto const sle = env.le(Keylet{ltPAYCHAN, chan});
            return sle ? (*sle)[sfBalance] : STAmount{};
        };

        env.disableFeature(featureQuantumFalcon);
        env.close();
        env(claim(XRP(10)), Ter(temMALFORMED));
        env.close();
        BEAST_EXPECT(channelBalance() == XRP(0));

        env.enableFeature(featureQuantumFalcon);
        env.close();
        env(claim(XRP(20)));
        env.close();
        BEAST_EXPECT(channelBalance() == XRP(20));
    }

    void
    testMessageKey()
    {
        using namespace jtx;
        testcase("AccountSet with a Falcon MessageKey");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice"};
            env.fund(XRP(1000), alice);
            env.close();

            auto const key = randomKeyPair(KeyType::Falcon).first;
            auto jv = noop(alice);
            jv[sfMessageKey.jsonName] = strHex(key.slice());
            env(jv, Ter(falcon ? TER{tesSUCCESS} : TER{telBAD_PUBLIC_KEY}));
            env.close();
            auto const sle = env.le(alice);
            BEAST_EXPECT(sle && sle->isFieldPresent(sfMessageKey) == falcon);
        }
    }

    void
    testSetRegularKeyFee()
    {
        using namespace jtx;
        testcase("SetRegularKey fee for a Falcon master key");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice", KeyType::Falcon};
            env.fund(XRP(1000), noripple(alice));
            env.close();

            STTx const tx(ttREGULAR_KEY_SET, [&alice](auto& obj) {
                obj.setAccountID(sfAccount, alice.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, alice.pk().slice());
            });
            auto const fee = SetRegularKey::calculateBaseFee(*env.current(), tx);
            if (falcon)
            {
                BEAST_EXPECT(fee == XRPAmount{0});
            }
            else
            {
                BEAST_EXPECT(fee == Transactor::calculateBaseFee(*env.current(), tx));
            }
        }
    }

    void
    testSTTxCheckSign()
    {
        testcase("STTx::checkSign of a Falcon signature");
        auto const keys = randomKeyPair(KeyType::Falcon);
        STTx tx(ttACCOUNT_SET, [&keys](auto& obj) {
            obj.setAccountID(sfAccount, calcAccountID(keys.first));
            obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
            obj.setFieldU32(sfSequence, 1);
            obj.setFieldVL(sfSigningPubKey, keys.first.slice());
        });
        tx.sign(keys.first, keys.second);

        std::unordered_set<uint256, beast::Uhash<>> const none;
        std::unordered_set<uint256, beast::Uhash<>> const falconRules{featureQuantumFalcon};
        BEAST_EXPECT(!tx.checkSign(Rules{none}));
        BEAST_EXPECT(tx.checkSign(Rules{falconRules}));
    }

    void
    testTransactorSignerChecks()
    {
        using namespace jtx;
        testcase("Transactor signer checks of a Falcon key");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const alice{"alice", KeyType::Falcon};
            Account const bob{"bob"};
            Account const carol{"carol", KeyType::Falcon};
            env.fund(XRP(1000), noripple(alice), bob, noripple(carol));
            env.close();
            env(signers(bob, 1, {{carol, 1}}));
            env.close();

            // alice signs with her Falcon master key
            STTx const single(ttACCOUNT_SET, [&alice](auto& obj) {
                obj.setAccountID(sfAccount, alice.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, alice.pk().slice());
            });
            auto const singleResult = SignerChecks::checkSign(
                *env.current(), TapNone, std::nullopt, alice.id(), single, env.journal);
            BEAST_EXPECT(falcon ? singleResult == tesSUCCESS : singleResult == tefBAD_AUTH);

            // carol multisigns for bob with her Falcon master key
            STObject signer(sfSigner);
            signer.setAccountID(sfAccount, carol.id());
            signer.setFieldVL(sfSigningPubKey, carol.pk().slice());
            signer.setFieldVL(sfTxnSignature, Blob{0x01});
            STArray signerArray(sfSigners, 1);
            signerArray.push_back(std::move(signer));
            STTx const multi(ttACCOUNT_SET, [&bob, &signerArray](auto& obj) {
                obj.setAccountID(sfAccount, bob.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{20}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, Slice{});
                obj.setFieldArray(sfSigners, signerArray);
            });
            auto const multiResult =
                SignerChecks::checkMultiSign(*env.current(), TapNone, bob.id(), multi, env.journal);
            BEAST_EXPECT(falcon ? multiResult == tesSUCCESS : multiResult == tefBAD_SIGNATURE);
        }
    }

    void
    testLoanSetCounterparty()
    {
        using namespace jtx;
        testcase("LoanSet counterparty with a Falcon key");
        for (bool const falcon : {false, true})
        {
            Env env{*this, features(falcon)};
            Account const lender{"lender"};
            Account const borrower{"borrower", KeyType::Falcon};
            env.fund(XRP(1000), lender, noripple(borrower));
            env.close();

            // preflight runs the key check; the submit RPC's signature check would refuse first
            auto const jt = env.jt(
                loan::set(lender, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, borrower));
            if (!BEAST_EXPECT(jt.stx))
                continue;
            auto const result =
                preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal);
            BEAST_EXPECTS((result.ter == temBAD_SIGNATURE) != falcon, transToken(result.ter));
        }
    }

    // Submits `jt` with featureQuantumFalcon disabled, then enables the amendment and submits the
    // same signed blob again: the first submit is refused and the second applies.
    void
    submitAcrossActivation(jtx::Env& env, jtx::JTx const& jt)
    {
        if (!BEAST_EXPECT(jt.stx))
            return;
        Serializer s;
        jt.stx->add(s);
        auto const blob = strHex(s.slice());

        auto const refused = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(refused[jss::error] == "invalidTransaction", refused.toStyledString());
        BEAST_EXPECTS(
            refused[jss::error_exception].asString().starts_with(
                "fails local checks: Invalid signature"),
            refused.toStyledString());
        env.close();

        env.enableFeature(featureQuantumFalcon);
        env.close();
        auto const applied = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
    }

    void
    testSignatureVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Signature verdict across activation");

        // A transaction refused because featureQuantumFalcon is disabled is judged again once the
        // amendment is enabled: the same signed blob, submitted twice, applies the second time.
        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Falcon};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        submitAcrossActivation(env, env.jt(pay(alice, bob, XRP(10))));
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

    void
    testSignBeforeActivation()
    {
        using namespace jtx;
        testcase("sign, sign_for and submit with a Falcon key before activation");

        // Signing is outside consensus: sign, sign_for and submit return a Falcon signature
        // whether or not featureQuantumFalcon is enabled, and the signed blobs apply once it is.
        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Falcon};
        Account const bob{"bob"};
        Account const carol{"carol", KeyType::Falcon};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();
        env(signers(bob, 1, {{carol, 1}}));
        env.close();

        auto const call = [&env](std::string const& method, json::Value const& params) {
            return env.rpc("json", method, to_string(params))[jss::result];
        };

        json::Value single;
        single[jss::key_type] = "falcon";
        single[jss::passphrase] = "alice";
        single[jss::tx_json] = pay(alice, bob, XRP(10));
        json::Value const signedTx = call("sign", single);
        BEAST_EXPECTS(!signedTx.isMember(jss::error), signedTx.toStyledString());
        BEAST_EXPECT(signedTx[jss::tx_json][jss::SigningPubKey] == strHex(alice.pk()));

        // submit with a passphrase signs too; the server then refuses the signature.
        auto const submitted = call("submit", single);
        BEAST_EXPECTS(!submitted.isMember(jss::error), submitted.toStyledString());
        BEAST_EXPECTS(
            submitted[jss::engine_result] == "temBAD_SIGNATURE", submitted.toStyledString());
        BEAST_EXPECT(submitted[jss::tx_json][jss::SigningPubKey] == strHex(alice.pk()));

        json::Value multi;
        multi[jss::account] = carol.human();
        multi[jss::key_type] = "falcon";
        multi[jss::passphrase] = "carol";
        multi[jss::tx_json] = noop(bob);
        multi[jss::tx_json][jss::Sequence] = env.seq(bob);
        multi[jss::tx_json][jss::Fee] = (2 * env.current()->fees().base).jsonClipped();
        multi[jss::tx_json][jss::SigningPubKey] = "";
        json::Value const signedFor = call("sign_for", multi);
        BEAST_EXPECTS(!signedFor.isMember(jss::error), signedFor.toStyledString());
        BEAST_EXPECT(
            signedFor[jss::tx_json][jss::Signers][0u][jss::Signer][jss::SigningPubKey] ==
            strHex(carol.pk()));

        env.enableFeature(featureQuantumFalcon);
        env.close();
        auto const bobSeq = env.seq(bob);
        STAmount const bobBalance = env.balance(bob).value();
        auto const multiFee = 2 * env.current()->fees().base;
        for (json::Value const* result : {&signedTx, &signedFor})
        {
            json::Value submit;
            submit[jss::tx_blob] = (*result)[jss::tx_blob];
            auto const applied = call("submit", submit);
            BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        }
        env.close();
        BEAST_EXPECT(env.balance(bob).value() == bobBalance + XRP(10) - drops(multiFee));
        BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
    }

    void
    testMultiSignVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Multisigned verdict across activation");

        // The same for a transaction whose only Falcon key is a multisigner's.
        Env env{*this, features(false)};
        Account const alice{"alice"};
        Account const carol{"carol", KeyType::Falcon};
        env.fund(XRP(1000), alice);
        env.close();
        env(signers(alice, 1, {{carol, 1}}));
        env.close();

        auto const seq = env.seq(alice);
        submitAcrossActivation(
            env, env.jt(noop(alice), Msig(carol), Fee(2 * env.current()->fees().base)));
        BEAST_EXPECT(env.seq(alice) == seq + 1);
    }

    void
    testFalconGatesSignature()
    {
        using namespace jtx;
        testcase("falconGatesSignature reads every signature object");

        Env env{*this, features(false)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const sponsorAccount{"sponsor"};
        Account const fal{"fal", KeyType::Falcon};
        env.fund(XRP(1000), alice, bob, sponsorAccount, noripple(fal));
        env.close();

        std::unordered_set<UInt256, beast::Uhash<>> const none;
        std::unordered_set<UInt256, beast::Uhash<>> const falconSet{featureQuantumFalcon};
        Rules const off{none};
        Rules const on{falconSet};
        auto const gated = [&off](JTx const& jt) {
            return jt.stx && falconGatesSignature(*jt.stx, off);
        };

        // A Falcon key in each signature object, and in the Signers of each.
        BEAST_EXPECT(gated(env.jt(noop(fal))));
        BEAST_EXPECT(gated(env.jt(noop(alice), Msig(fal))));
        BEAST_EXPECT(gated(
            env.jt(loan::set(alice, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, fal))));
        BEAST_EXPECT(gated(
            env.jt(loan::set(alice, UInt256{1}, Number{100}), Msig(sfCounterpartySignature, fal))));
        BEAST_EXPECT(gated(
            env.jt(noop(alice), sponsor::As(fal, spfSponsorFee), Sig(sfSponsorSignature, fal))));
        BEAST_EXPECT(gated(env.jt(
            noop(alice),
            sponsor::As(sponsorAccount, spfSponsorFee),
            Msig(sfSponsorSignature, fal))));

        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        auto const seq = env.seq(alice);
        BEAST_EXPECT(gated(env.jt(
            batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(fal, bob, XRP(1)), env.seq(fal)),
            batch::Sig(fal))));
        BEAST_EXPECT(gated(env.jt(
            batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(bob, alice, XRP(1)), env.seq(bob)),
            batch::Msig(bob, {fal}))));

        // No Falcon key, or featureQuantumFalcon enabled.
        BEAST_EXPECT(!gated(env.jt(noop(alice))));
        auto const falTx = env.jt(noop(fal));
        BEAST_EXPECT(falTx.stx && !falconGatesSignature(*falTx.stx, on));
    }

public:
    void
    run() override
    {
        testPayment();
        testMultiSign();
        testBatchSigner();
        testPayChanCreate();
        testPayChanClaim();
        testMessageKey();
        testSetRegularKeyFee();
        testSTTxCheckSign();
        testTransactorSignerChecks();
        testLoanSetCounterparty();
        testSignatureVerdictAcrossActivation();
        testMultiSignVerdictAcrossActivation();
        testSignBeforeActivation();
        testFalconGatesSignature();
    }
};

BEAST_DEFINE_TESTSUITE(FalconAmendment, app, xrpl);

}  // namespace xrpl::test
