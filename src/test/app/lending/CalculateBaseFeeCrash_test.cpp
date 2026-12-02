#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/trust.h>

#include <xrpld/app/misc/Transaction.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/applySteps.h>

#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>

namespace xrpl::test {

// Runs a transaction whose calculateBaseFee throws through the real
// transaction-processing path: NetworkOPs -> JobQueue thread -> TxQ.
//
// That thread has no exception handler, so calculateBaseFee must not let an
// exception escape: one that did would terminate the server inside
// rendezvous().
//
// LoanPay is used only because it is the one transactor whose fee calculation
// can throw (Number overflow on a huge Amount, with fixCleanup3_1_3 off).
class CalculateBaseFeeCrash_test : public LoanTestBase
{
    struct LoanSetup
    {
        jtx::Account alice;
        jtx::PrettyAsset usd;
        Keylet loanKeylet;
        std::uint32_t paymentRemaining;
    };

    /**
     * Create an IOU loan with enough payments left that LoanPay's fee
     * calculation reaches the arithmetic that can overflow.
     *
     * @param env The environment to create the loan in.
     * @return The borrower, the loan asset, the loan keylet and the number of
     *     payments remaining, or nullopt if the loan was not created.
     */
    std::optional<LoanSetup>
    createLoan(jtx::Env& env)
    {
        using namespace jtx;
        using namespace loan;
        using namespace lending;

        Account const issuer{"issuer"};
        Account const alice{"alice"};

        env.fund(XRP(10'000), issuer, alice);
        env.close();
        env(fset(issuer, asfDefaultRipple));
        env.close();

        // The amount must be an IOU: XRP is capped too low to overflow.
        PrettyAsset const usd{issuer["USD"]};
        env(trust(alice, usd(10'000'000)));
        env.close();
        env(pay(issuer, alice, usd(2'000'000)));
        env.close();

        auto const broker = createVaultAndBroker(env, usd, alice);
        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return std::nullopt;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(alice, broker.brokerID, usd(1'000).value()),
            Sig(sfCounterpartySignature, alice),
            kPaymentTotal(50),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return std::nullopt;
        std::uint32_t const paymentRemaining = loanSle->at(sfPaymentRemaining);
        // With fewer payments left than this, calculateBaseFee returns early
        // and never reaches the arithmetic that overflows.
        BEAST_EXPECT(paymentRemaining > kLoanPaymentsPerFeeIncrement);

        return LoanSetup{
            .alice = alice,
            .usd = usd,
            .loanKeylet = loanKeylet,
            .paymentRemaining = paymentRemaining,
        };
    }

    /**
     * Submit a transaction the way a peer-relayed one arrives (bLocal = false):
     * it is queued and applied later on a JobQueue thread. Wait for that job.
     *
     * @param env The environment to submit to.
     * @param jt The signed transaction.
     * @return The processed transaction.
     */
    static std::shared_ptr<Transaction>
    processRelayed(jtx::Env& env, jtx::JTx const& jt)
    {
        std::string reason;
        auto transaction = std::make_shared<Transaction>(jt.stx, reason, env.app());
        env.app().getOPs().processTransaction(transaction, false, false, NetworkOPs::FailHard::No);
        env.app().getJobQueue().rendezvous();
        return transaction;
    }

    void
    testThrowingFeeCalculationOnJobQueueThread()
    {
        testcase("calculateBaseFee throwing on a JobQueue thread does not crash");

        using namespace jtx;
        using namespace loan;

        Env env(*this, all_ - fixCleanup3_1_3);
        auto const loan = createLoan(env);
        if (!loan)
            return;

        // Sign the transaction without submitting it.
        auto const jt = env.jt(pay(loan->alice, loan->loanKeylet.key, loan->usd(Number(1, 70))));
        auto const transaction = processRelayed(env, jt);

        // Still alive. The transaction was rejected and nothing changed.
        BEAST_EXPECT(!transaction->getApplying());
        BEAST_EXPECT(transaction->getResult() == tefEXCEPTION);
        auto const after = env.le(loan->loanKeylet);
        if (BEAST_EXPECT(after))
        {
            BEAST_EXPECT(after->at(sfPaymentRemaining) == loan->paymentRemaining);
        }
    }

    void
    testNegativeAmountFeeGuard(bool fixEnabled)
    {
        testcase(
            std::format(
                "negative Amount fee guard, fixCleanup3_4_0 {}",
                fixEnabled ? "enabled" : "disabled"));

        using namespace jtx;
        using namespace loan;

        // fixCleanup3_1_3 caps the positive-overpayment overflow. Without
        // fixCleanup3_4_0, LoanPay::calculateBaseFee still runs the legacy
        // arithmetic on a negative Amount and throws.
        Env env(*this, fixEnabled ? all_ : all_ - fixCleanup3_4_0);
        auto const loan = createLoan(env);
        if (!loan)
            return;

        // Negative Amount, huge magnitude. Sign the transaction without
        // submitting it.
        auto const jt = env.jt(pay(loan->alice, loan->loanKeylet.key, loan->usd(Number(-1, 70))));

        // normalCost is Transactor::calculateBaseFee: one base fee, since a
        // singly-signed LoanPay carries neither sfSigners nor sfSponsorSignature.
        auto const normalCost = env.current()->fees().base;

        // The guarded branch, checked directly.
        auto const computed = calculateBaseFee(*env.current(), *jt.stx);
        if (fixEnabled)
        {
            if (BEAST_EXPECT(computed.has_value()))
                BEAST_EXPECT(*computed == normalCost);
        }
        else
        {
            // The int64 cast overflows; invokeCalculateBaseFee turns the
            // exception into tefEXCEPTION.
            if (BEAST_EXPECT(!computed.has_value()))
                BEAST_EXPECT(computed.error() == tefEXCEPTION);
        }

        // The same difference as observed through the real processing path.
        // preflight rejects the transaction with temBAD_AMOUNT either way, but
        // NetworkOPsImp::apply still calls getTxQ().getTxRequiredFeeAndSeq() ->
        // calculateBaseFee for it on the JobQueue thread. Without
        // fixCleanup3_4_0 that call throws, so this also shows that the throw
        // does not escape the thread.
        auto const transaction = processRelayed(env, jt);

        BEAST_EXPECT(!transaction->getApplying());
        BEAST_EXPECT(transaction->getResult() == temBAD_AMOUNT);

        auto const state = transaction->getCurrentLedgerState();
        if (fixEnabled)
        {
            // getTxRequiredFeeAndSeq succeeded, so the required fee was
            // recorded. An unloaded open ledger scales at exactly kBaseLevel,
            // so the reported minimum is normalCost.
            if (BEAST_EXPECT(state.has_value()))
            {
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                BEAST_EXPECT(state->minFeeRequired == normalCost);
            }
        }
        else
        {
            // getTxRequiredFeeAndSeq returned tefEXCEPTION, so
            // setCurrentLedgerState was never called. There is no fee to
            // report at all, rather than a reported fee of zero.
            BEAST_EXPECT(!state.has_value());
        }

        // The loan is untouched in both configurations.
        auto const after = env.le(loan->loanKeylet);
        if (BEAST_EXPECT(after))
        {
            BEAST_EXPECT(after->at(sfPaymentRemaining) == loan->paymentRemaining);
        }
    }

public:
    void
    run() override
    {
        testThrowingFeeCalculationOnJobQueueThread();
        testNegativeAmountFeeGuard(false);
        testNegativeAmountFeeGuard(true);
    }
};

BEAST_DEFINE_TESTSUITE(CalculateBaseFeeCrash, tx, xrpl);

}  // namespace xrpl::test
