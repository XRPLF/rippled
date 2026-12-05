#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/txflags.h>
#include <test/jtx/utility.h>

#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/TxQ.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace xrpl::test {

class NetworkOPs_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testAllBadHeldTransactions();
        testSubmitTransactionPaths();

        auto const all = jtx::testableAmendments();
        testPreProcessReferenceVerdict(all);
        testPreProcessReferenceVerdict(all - featureQuantumUOV);
        testApplyBatchOutcomes();
        testPoppedTransactionLimit();
    }

    void
    testAllBadHeldTransactions()
    {
        // All transactions are already marked as SF_BAD, and we should be able
        // to handle the case properly without an assertion failure
        testcase("No valid transactions in batch");

        std::string logs;

        {
            using namespace jtx;
            auto const alice = Account{"alice"};
            Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};
            env.memoize(env.master);
            env.memoize(alice);

            auto const jtx = env.jt(ticket::create(alice, 1), Seq(1), Fee(10));

            auto const transactionId = jtx.stx->getTransactionID();
            env.app().getHashRouter().setFlags(transactionId, HashRouterFlags::HELD);

            env(jtx, Json(jss::Sequence, 1), Ter(terNO_ACCOUNT));

            env.app().getHashRouter().setFlags(transactionId, HashRouterFlags::BAD);

            env.close();
        }

        BEAST_EXPECT(logs.contains("No transaction to process!"));
    }

    void
    testSubmitTransactionPaths()
    {
        testcase("submitTransaction paths");
        using namespace jtx;

        // Every log level is on, so that each log statement on these paths
        // runs. The text is not checked.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto& ops = env.app().getOPs();
        // submitTransaction is asynchronous: wait for its job, then close.
        auto const submitAndClose = [&](std::shared_ptr<STTx const> const& stx) {
            ops.submitTransaction(stx);
            env.app().getJobQueue().rendezvous();
            env.close();
        };

        // Each Payment has its own amount, so that each has its own
        // transaction ID. None of the first four is applied.
        {
            // The server has never been in sync with the network.
            JTx const jt = env.jt(pay(alice, bob, XRP(2)));
            ops.setNeedNetworkLedger();
            ops.submitTransaction(jt.stx);
            env.app().getJobQueue().rendezvous();
            ops.clearNeedNetworkLedger();
            env.close();
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // An inner transaction of a Batch, submitted alone.
            JTx const jt = env.jt(pay(alice, bob, XRP(3)), Txflags(tfInnerBatchTxn));
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A transaction ID that the HashRouter holds as bad.
            JTx const jt = env.jt(pay(alice, bob, XRP(4)));
            env.app().getHashRouter().setFlags(jt.stx->getTransactionID(), HashRouterFlags::BAD);
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A signature with changed bits.
            JTx const jt = env.jt(pay(alice, bob, XRP(5)));
            STTx local = *jt.stx;
            auto badSig = local.getFieldVL(sfTxnSignature);
            badSig[20] ^= 0xAA;
            local.setFieldVL(sfTxnSignature, badSig);
            submitAndClose(std::make_shared<STTx const>(local));
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A valid Payment is applied.
            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'001)));
        }
    }

    // Submit `stx` through processTransaction and wait for the jobs that it
    // started. The Transaction that NetworkOPs worked on is returned.
    static std::shared_ptr<Transaction>
    process(
        jtx::Env& env,
        std::shared_ptr<STTx const> const& stx,
        bool local,
        NetworkOPs::FailHard failType = NetworkOPs::FailHard::No)
    {
        std::string reason;
        auto transaction = std::make_shared<Transaction>(stx, reason, env.app());
        env.app().getOPs().processTransaction(transaction, false, local, failType);
        env.app().getJobQueue().rendezvous();
        return transaction;
    }

    void
    testPreProcessReferenceVerdict(FeatureBitset features)
    {
        testcase("Bad signature of a transaction signed with a UOV reference");
        using namespace jtx;

        bool const uov = features[featureQuantumUOV];
        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const seed =
            strUnHex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
        if (!BEAST_EXPECT(seed))
            return;
        auto const keyForm = uovKeyForm(makeSlice(*seed));
        auto const reference = pq::makeReference(pq::calcAccountID(makeSlice(keyForm)));

        // An AccountSet of alice signed by the key, with the key's account
        // reference as SigningPubKey.
        auto const signedNoop = [&](bool changeSignature) {
            STTx tx = *env.jt(noop(alice)).stx;
            tx.setFieldVL(sfSigningPubKey, reference);
            Serializer data;
            data.add32(HashPrefix::TxSign);
            tx.addWithoutSigningFields(data);
            auto signature = uovSign(makeSlice(*seed), data.slice());
            if (changeSignature)
                signature[10] ^= 0xFF;
            tx.setFieldVL(sfTxnSignature, signature);
            // Parsed again, so that the transaction ID covers the new fields.
            Serializer s;
            tx.add(s);
            SerialIter sit{s.slice()};
            return std::make_shared<STTx const>(std::ref(sit));
        };

        auto& router = env.app().getHashRouter();
        std::shared_ptr<STTx const> stx;
        if (uov)
        {
            // alice publishes the key. The key signs the transaction for
            // her account, which shows that she has the key.
            json::Value publish;
            publish[jss::TransactionType] = jss::PQKeySet;
            publish[jss::Account] = alice.human();
            publish[sfPQPublicKey.jsonName] = strHex(keyForm);
            auto const possession = [&](Env&, JTx& jt) {
                jt.postSigners.emplace_back([&](Env&, JTx& jtx) {
                    auto const data =
                        buildMultiSigningData(parse(jtx.jv), alice.id(), HashPrefix::TxMultiSign);
                    jtx.jv[sfPQKeySignature.jsonName] =
                        strHex(uovSign(makeSlice(*seed), data.slice()));
                });
            };
            // The fee is the base fee and one drop for each of the 46'593
            // bytes of the key form.
            env(publish, possession, Fee(drops(env.current()->fees().base + XRPAmount{46'593})));
            env.close();

            // The signature verifies with the published key; with one byte
            // changed it does not.
            auto const good = signedNoop(false);
            BEAST_EXPECT(
                checkValidity(
                    router,
                    *good,
                    env.current()->rules(),
                    env.app().getNetworkIDService().getNetworkID(),
                    env.current())
                    .first == Validity::Valid);
            stx = signedNoop(true);
        }
        else
        {
            // Without QuantumUOV no reference verifies.
            stx = signedNoop(false);
        }

        auto const transaction = process(env, stx, true);
        BEAST_EXPECT(transaction->getStatus() == TransStatus::INVALID);
        BEAST_EXPECTS(
            transaction->getResult() == temBAD_SIGNATURE, transToken(transaction->getResult()));
        BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        // The verdict is kept only with QuantumUOV: without it, the same
        // transaction can verify after the amendment.
        BEAST_EXPECT(any(router.getFlags(stx->getTransactionID()) & HashRouterFlags::BAD) == uov);
    }

    // The result, the status and the relay of a transaction that
    // processTransaction or processTransactionSet applied.
    void
    expectOutcome(
        std::shared_ptr<Transaction> const& transaction,
        TER result,
        TransStatus status,
        bool broadcast,
        int line)
    {
        if (!BEAST_EXPECTS(transaction, "no transaction, line " + std::to_string(line)))
            return;
        auto const where = " line " + std::to_string(line);
        BEAST_EXPECTS(
            transaction->getResult() == result, transToken(transaction->getResult()) + where);
        BEAST_EXPECTS(
            transaction->getStatus() == status,
            std::to_string(static_cast<int>(transaction->getStatus())) + where);
        BEAST_EXPECTS(
            transaction->getSubmitResult().broadcast == broadcast,
            (broadcast ? "not relayed," : "relayed,") + where);
    }

    void
    testApplyBatchOutcomes()
    {
        testcase("Outcomes of a transaction batch");
        using namespace jtx;

        {
            // One batch of two transactions: the first does not apply and
            // the second does.
            Env env{*this};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            // The set gives its transactions in the order of their
            // accounts.
            bool const aliceFirst = alice.id() < bob.id();
            auto const& first = aliceFirst ? alice : bob;
            auto const& second = aliceFirst ? bob : alice;
            auto const lowFee = env.jt(noop(first), Fee(1)).stx;
            auto const paid = env.jt(noop(second)).stx;
            CanonicalTXSet set{uint256{}};
            set.insert(lowFee);
            set.insert(paid);
            BEAST_EXPECT(set.begin()->second->getTransactionID() == lowFee->getTransactionID());

            env.app().getOPs().processTransactionSet(set);
            env.app().getJobQueue().rendezvous();

            auto& master = env.app().getMasterTransaction();
            expectOutcome(
                master.fetchFromCache(lowFee->getTransactionID()),
                telINSUF_FEE_P,
                TransStatus::HELD,
                false,
                __LINE__);
            expectOutcome(
                master.fetchFromCache(paid->getTransactionID()),
                tesSUCCESS,
                TransStatus::INCLUDED,
                true,
                __LINE__);
            BEAST_EXPECT(!env.current()->txExists(lowFee->getTransactionID()));
            BEAST_EXPECT(env.current()->txExists(paid->getTransactionID()));
        }
        {
            // A fail-hard transaction that does not apply is neither held
            // nor relayed.
            Env env{*this};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            auto const stx = env.jt(noop(alice), Seq(env.seq(alice) + 1)).stx;
            auto const transaction = process(env, stx, true, NetworkOPs::FailHard::Yes);
            expectOutcome(transaction, terPRE_SEQ, TransStatus::NEW, false, __LINE__);
            BEAST_EXPECT(!transaction->getSubmitResult().any());
            BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A queued transaction is relayed. The open ledger has more
            // transactions than the three that it expects, so the next one
            // at the base fee is queued.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->section(Sections::kTransactionQueue)
                            .set(Keys::kMinimumTxnInLedgerStandalone, "3");
                        return cfg;
                    })};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();
            auto const metrics = env.app().getTxQ().getMetrics(*env.current());
            BEAST_EXPECTS(metrics.txPerLedger == 3, std::to_string(metrics.txPerLedger));
            for (auto i = metrics.txInLedger; i <= metrics.txPerLedger; ++i)
                env(noop(alice));

            auto const stx = env.jt(noop(alice)).stx;
            auto const transaction = process(env, stx, true);
            expectOutcome(transaction, terQUEUED, TransStatus::HELD, true, __LINE__);
            BEAST_EXPECT(transaction->getSubmitResult().queued);
            BEAST_EXPECT(!transaction->getSubmitResult().applied);
            BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A transaction submitted a second time is not relayed again.
            Env env{*this};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            auto const stx = env.jt(noop(alice)).stx;
            expectOutcome(
                process(env, stx, true), tesSUCCESS, TransStatus::INCLUDED, true, __LINE__);

            // A server that is not in sync relays a local transaction that
            // did not apply, unless it relayed that transaction before.
            auto& ops = env.app().getOPs();
            ops.setMode(OperatingMode::SYNCING);
            BEAST_EXPECT(ops.getOperatingMode() != OperatingMode::FULL);
            auto const again = process(env, stx, true);
            ops.setMode(OperatingMode::FULL);
            expectOutcome(again, tefPAST_SEQ, TransStatus::OBSOLETE, false, __LINE__);
            BEAST_EXPECT(env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A transaction of an account that is not in the ledger is held.
            // Its ledger state has sequence 0 for the account.
            Env env{*this};
            Account const carol{"carol"};
            env.memoize(carol);

            auto const stx = env.jt(noop(carol), Seq(1), Fee(10)).stx;
            auto const transaction = process(env, stx, true);
            expectOutcome(transaction, terNO_ACCOUNT, TransStatus::HELD, false, __LINE__);
            auto const state = transaction->getCurrentLedgerState();
            BEAST_EXPECT(state);
            if (!state)
                return;
            BEAST_EXPECTS(state->accountSeqNext == 0, std::to_string(state->accountSeqNext));
            BEAST_EXPECTS(state->accountSeqAvail == 0, std::to_string(state->accountSeqAvail));
        }
    }

    void
    testPoppedTransactionLimit()
    {
        testcase("Limit of held transactions popped for one applied transaction");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // 11 transactions of alice, each with a ticket that she does not
        // have yet. They are not local, so the server holds them only in
        // its set of held transactions.
        std::uint32_t const createSeq = env.seq(alice);
        std::vector<std::shared_ptr<STTx const>> held;
        for (std::uint32_t i = 1; i <= 11; ++i)
        {
            held.push_back(env.jt(noop(alice), ticket::Use(createSeq + i)).stx);
            expectOutcome(
                process(env, held.back(), false),
                terPRE_TICKET,
                TransStatus::HELD,
                false,
                __LINE__);
        }

        // The TicketCreate that makes the 11 tickets applies. The server
        // then takes held transactions of alice, and applies 10 of them.
        expectOutcome(
            process(env, env.jt(ticket::create(alice, 11)).stx, true),
            tesSUCCESS,
            TransStatus::INCLUDED,
            true,
            __LINE__);
        for (std::size_t i = 0; i < 10; ++i)
        {
            BEAST_EXPECTS(env.current()->txExists(held[i]->getTransactionID()), std::to_string(i));
        }
        BEAST_EXPECT(!env.current()->txExists(held[10]->getTransactionID()));

        // The eleventh was taken from the held transactions and not
        // applied: the next ledger does not apply it, and its ticket stays.
        env.close();
        BEAST_EXPECT(!env.closed()->txExists(held[10]->getTransactionID()));
        BEAST_EXPECT(!env.current()->txExists(held[10]->getTransactionID()));
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }
};

BEAST_DEFINE_TESTSUITE(NetworkOPs, app, xrpl);

}  // namespace xrpl::test
