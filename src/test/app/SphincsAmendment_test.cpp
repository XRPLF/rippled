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
#include <test/jtx/regkey.h>
#include <test/jtx/rpc.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/account/SetRegularKey.h>

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace xrpl::test {

// Every ledger path that accepts a SLH-DSA key accepts it only while featureQuantumSphincs is
// enabled, and each gate reads the amendment of its key's own row.
class SphincsAmendment_test : public beast::unit_test::Suite
{
    static FeatureBitset
    features(bool sphincs)
    {
        auto const all = jtx::testableAmendments();
        return sphincs ? all : all - featureQuantumSphincs;
    }

    void
    testPayment()
    {
        using namespace jtx;
        testcase("SLH-DSA-signed Payment");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice", KeyType::Sphincs};
            Account const bob{"bob"};
            env.fund(XRP(1000), noripple(alice), bob);
            env.close();

            if (sphincs)
            {
                env(pay(alice, bob, XRP(10)));
            }
            else
            {
                env(pay(alice, bob, XRP(10)),
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (sphincs ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testMultiSign()
    {
        using namespace jtx;
        testcase("SLH-DSA multisign signer");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            Account const carol{"carol", KeyType::Sphincs};
            env.fund(XRP(1000), alice);
            env.close();
            env(signers(alice, 1, {{carol, 1}}));
            env.close();

            auto const seq = env.seq(alice);
            auto const fee = Fee(2 * env.current()->fees().base);
            if (sphincs)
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
            BEAST_EXPECT(env.seq(alice) == (sphincs ? seq + 1 : seq));
        }
    }

    void
    testMultiSignAllSigners()
    {
        using namespace jtx;
        testcase("32 SLH-DSA multisign signers");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            env.fund(XRP(1000), alice);
            env.close();

            std::vector<Signer> list;
            std::vector<Reg> regs;
            for (std::size_t i = 0; i < STTx::kMaxMultiSigners; ++i)
            {
                Account const signer{"signer" + std::to_string(i), KeyType::Sphincs};
                list.emplace_back(signer, 1);
                regs.emplace_back(signer);
            }
            env(signers(alice, STTx::kMaxMultiSigners, list));
            env.close();

            auto const seq = env.seq(alice);
            auto const jt = env.jt(
                noop(alice),
                Msig(regs),
                Fee((STTx::kMaxMultiSigners + 1) * env.current()->fees().base));
            if (!BEAST_EXPECT(jt.stx))
                continue;
            Serializer s;
            jt.stx->add(s);
            BEAST_EXPECTS(s.size() < kTxMaxSizeBytes, std::to_string(s.size()));
            BEAST_EXPECTS(s.size() > STTx::kMaxMultiSigners * 7856, std::to_string(s.size()));
            if (sphincs)
            {
                env(jt);
            }
            else
            {
                env(jt, Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.seq(alice) == (sphincs ? seq + 1 : seq));
        }
    }

    void
    testBatchSigners()
    {
        using namespace jtx;
        testcase("Batch with SLH-DSA batch signers");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(1000), alice, bob);
            env.close();

            // One inner Payment from each of kMaxBatchTxCount SLH-DSA accounts, so each signs the
            // batch.
            std::vector<Account> senders;
            for (std::size_t i = 0; i < kMaxBatchTxCount; ++i)
            {
                senders.emplace_back("sender" + std::to_string(i), KeyType::Sphincs);
                env.fund(XRP(1000), noripple(senders.back()));
            }
            env.close();

            auto const batchFee = batch::calcBatchFee(env, kMaxBatchTxCount, kMaxBatchTxCount);
            auto jv = batch::outer(alice, env.seq(alice), batchFee, tfAllOrNothing);
            for (std::size_t i = 0; i < senders.size(); ++i)
            {
                jv[jss::RawTransactions][i][jss::RawTransaction] =
                    batch::Inner(pay(senders[i], bob, XRP(1)), env.seq(senders[i])).getTxn();
            }
            batch::Sig const batchSigners{std::vector<Reg>(senders.begin(), senders.end())};
            if (sphincs)
            {
                env(jv, batchSigners);
            }
            else
            {
                env(jv,
                    batchSigners,
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (sphincs ? XRP(1000 + kMaxBatchTxCount) : XRP(1000)));
        }
    }

    void
    testPayChan()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("PaymentChannel with a SLH-DSA PublicKey");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(1000), alice, bob);
            env.close();

            auto const keys = randomKeyPair(KeyType::Sphincs);
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, XRP(100), 100s, keys.first),
                Ter(sphincs ? TER{tesSUCCESS} : TER{temMALFORMED}));
            env.close();
            if (!sphincs)
            {
                BEAST_EXPECT(!env.le(Keylet{ltPAYCHAN, chan}));
                continue;
            }

            Serializer msg;
            serializePayChanAuthorization(msg, chan, XRP(20).value().xrp());
            auto const sig = sign(keys.first, keys.second, msg.slice());
            env(paychan::claim(bob, chan, XRP(20), XRP(20), Slice(sig), keys.first));
            env.close();
            auto const sle = env.le(Keylet{ltPAYCHAN, chan});
            BEAST_EXPECT(sle && (*sle)[sfBalance] == XRP(20));
        }
    }

    void
    testMessageKey()
    {
        using namespace jtx;
        testcase("AccountSet with a SLH-DSA MessageKey");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            env.fund(XRP(1000), alice);
            env.close();

            auto const key = randomKeyPair(KeyType::Sphincs).first;
            auto jv = noop(alice);
            jv[sfMessageKey.jsonName] = strHex(key.slice());
            env(jv, Ter(sphincs ? TER{tesSUCCESS} : TER{telBAD_PUBLIC_KEY}));
            env.close();
            auto const sle = env.le(alice);
            BEAST_EXPECT(sle && sle->isFieldPresent(sfMessageKey) == sphincs);
        }
    }

    void
    testSetRegularKey()
    {
        using namespace jtx;
        testcase("SetRegularKey to a SLH-DSA key");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice"};
            Account const regular{"regular", KeyType::Sphincs};
            Account const bob{"bob"};
            env.fund(XRP(1000), alice, bob);
            env.close();

            env(regkey(alice, regular));
            env.close();
            if (sphincs)
            {
                env(pay(alice, bob, XRP(10)), Sig(regular));
            }
            else
            {
                env(pay(alice, bob, XRP(10)),
                    Sig(regular),
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (sphincs ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testLoanSetCounterparty()
    {
        using namespace jtx;
        testcase("LoanSet counterparty with a SLH-DSA key");
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const lender{"lender"};
            Account const borrower{"borrower", KeyType::Sphincs};
            env.fund(XRP(1000), lender, noripple(borrower));
            env.close();

            // preflight runs the key check; the submit RPC's signature check would refuse first
            auto const jt = env.jt(
                loan::set(lender, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, borrower));
            if (!BEAST_EXPECT(jt.stx))
                continue;
            auto const result =
                preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal);
            BEAST_EXPECTS((result.ter == temBAD_SIGNATURE) != sphincs, transToken(result.ter));
        }
    }

    void
    testSignRpc()
    {
        using namespace jtx;
        testcase("sign RPC with key_type sphincs");

        // Signing is outside consensus: sign returns a SLH-DSA signature with or without
        // QuantumSphincs, and submit refuses the signed blob until the amendment is enabled.
        for (bool const sphincs : {false, true})
        {
            Env env{*this, features(sphincs)};
            Account const alice{"alice", KeyType::Sphincs};
            Account const bob{"bob"};
            env.fund(XRP(1000), noripple(alice), bob);
            env.close();

            json::Value params;
            params[jss::key_type] = "sphincs";
            params[jss::passphrase] = "alice";
            params[jss::tx_json] = pay(alice, bob, XRP(10));
            auto const signedTx = env.rpc("json", "sign", to_string(params))[jss::result];
            BEAST_EXPECTS(!signedTx.isMember(jss::error), signedTx.toStyledString());
            BEAST_EXPECT(signedTx[jss::tx_json][jss::SigningPubKey] == strHex(alice.pk()));

            json::Value submit;
            submit[jss::tx_blob] = signedTx[jss::tx_blob];
            auto const result = env.rpc("json", "submit", to_string(submit))[jss::result];
            if (sphincs)
            {
                BEAST_EXPECTS(result[jss::engine_result] == "tesSUCCESS", result.toStyledString());
            }
            else
            {
                BEAST_EXPECTS(result[jss::error] == "invalidTransaction", result.toStyledString());
                BEAST_EXPECTS(
                    result[jss::error_exception] == "fails local checks: Invalid signature.",
                    result.toStyledString());
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (sphincs ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testSignatureVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Signature verdict across activation");

        // The same signed blob is refused before featureQuantumSphincs and applies after it: the
        // first verdict is not cached.
        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Sphincs};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        auto const jt = env.jt(pay(alice, bob, XRP(10)));
        if (!BEAST_EXPECT(jt.stx))
            return;
        Serializer s;
        jt.stx->add(s);
        auto const blob = strHex(s.slice());

        auto const refused = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(refused[jss::error] == "invalidTransaction", refused.toStyledString());
        env.close();

        env.enableFeature(featureQuantumSphincs);
        env.close();
        auto const applied = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

    void
    testGatesByRow()
    {
        using namespace jtx;
        testcase("Each key row is gated by its own amendment");

        // With QuantumSphincs on and QuantumFalcon off, a SLH-DSA key is accepted and a Falcon
        // key is still refused.
        Env env{*this, jtx::testableAmendments() - featureQuantumFalcon};
        Account const sph{"sph", KeyType::Sphincs};
        Account const fal{"fal", KeyType::Falcon};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(sph), noripple(fal), bob);
        env.close();

        env(pay(sph, bob, XRP(10)));
        env(pay(fal, bob, XRP(10)),
            Rpc("invalidTransaction", "fails local checks: Invalid signature."));
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1010));

        // keyGatesSignature names a transaction by the amendment of each key's own row.
        std::unordered_set<uint256, beast::Uhash<>> const none;
        std::unordered_set<uint256, beast::Uhash<>> const sphincsOnly{featureQuantumSphincs};
        std::unordered_set<uint256, beast::Uhash<>> const falconOnly{featureQuantumFalcon};
        std::unordered_set<uint256, beast::Uhash<>> const both{
            featureQuantumSphincs, featureQuantumFalcon};
        auto const sphTx = env.jt(noop(sph));
        auto const falTx = env.jt(noop(fal));
        auto const mixed = env.jt(noop(bob), Msig(sph, fal));
        if (!BEAST_EXPECT(sphTx.stx && falTx.stx && mixed.stx))
            return;
        BEAST_EXPECT(keyGatesSignature(*sphTx.stx, Rules{none}));
        BEAST_EXPECT(keyGatesSignature(*sphTx.stx, Rules{falconOnly}));
        BEAST_EXPECT(!keyGatesSignature(*sphTx.stx, Rules{sphincsOnly}));
        BEAST_EXPECT(keyGatesSignature(*falTx.stx, Rules{sphincsOnly}));
        BEAST_EXPECT(!keyGatesSignature(*falTx.stx, Rules{falconOnly}));
        BEAST_EXPECT(keyGatesSignature(*mixed.stx, Rules{sphincsOnly}));
        BEAST_EXPECT(keyGatesSignature(*mixed.stx, Rules{falconOnly}));
        BEAST_EXPECT(!keyGatesSignature(*mixed.stx, Rules{both}));
    }

public:
    void
    run() override
    {
        testPayment();
        testMultiSign();
        testMultiSignAllSigners();
        testBatchSigners();
        testPayChan();
        testMessageKey();
        testSetRegularKey();
        testLoanSetCounterparty();
        testSignRpc();
        testSignatureVerdictAcrossActivation();
        testGatesByRow();
    }
};

BEAST_DEFINE_TESTSUITE(SphincsAmendment, app, xrpl);

}  // namespace xrpl::test
