#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/txflags.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/NetworkOPs.h>

#include <memory>
#include <string>

namespace xrpl::test {

class NetworkOPs_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testAllBadHeldTransactions();
        testSubmitTransactionPaths();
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
};

BEAST_DEFINE_TESTSUITE(NetworkOPs, app, xrpl);

}  // namespace xrpl::test
