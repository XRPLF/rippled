#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/credentials.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_domains.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <cstdint>
#include <optional>

namespace xrpl::test {

class LoanCoverFreezeAuth_test : public LoanTestBase
{
private:
    void
    testSequentialFLCDepletion(FeatureBitset features)
    {
        testcase << "First-Loss Capital Depletion on Sequential Defaults";

        using namespace jtx;
        using namespace loan;
        using namespace loan_broker;

        Env env{*this, features};

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrowerA{"borrowerA"};
        Account const borrowerB{"borrowerB"};

        env.fund(XRP(1'000'000), issuer, lender, borrowerA, borrowerB);
        env.close();

        PrettyAsset const asset = xrpIssue();
        auto const vaultDepositAmount =
            asset(200'000);  // Enough for 2 x 50k loans plus interest/fees

        auto const brokerInfo = createVaultAndBroker(
            env,
            asset,
            lender,
            {
                .vaultDeposit = vaultDepositAmount.value(),
                .debtMax = 0,
                .coverRateMin = TenthBips32(20000),  // 20%
                .coverDeposit = 21'000,
                .managementFeeRate = TenthBips16(100),  // 0.1%
                .coverRateLiquidation = TenthBips32(100000),
            });
        auto const brokerKeylet = brokerInfo.brokerKeylet();

        // Create two identical loans: each 50,000 XRP principal (scaled down to
        // avoid funding issues) Total DebtTotal will be ~100,000 XRP (principal
        // + interest) Formula will calculate cover as: 100% × (20% × 100,000) =
        // 20,000 XRP So we need FLC = 20,000 XRP to be fully consumed by first
        // default
        auto const principalAmount = Number(50'000);
        auto const loanPaymentInterval = 2592000;  // 30 days
        auto const loanGracePeriod = 604800;       // 7 days

        // Create Loan A
        auto const loanATx = env.jt(
            set(borrowerA, brokerKeylet.key, principalAmount),
            Sig(sfCounterpartySignature, lender),
            kInterestRate(TenthBips32(500)),  // 5%
            kPaymentTotal(12),
            loan::kPaymentInterval(loanPaymentInterval),
            loan::kGracePeriod(loanGracePeriod),
            Fee(XRP(10)));  // Sufficient fee for multi-sig transaction
        env(loanATx);
        env.close();

        auto const loanAKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));

        // Create Loan B
        auto const loanBTx = env.jt(
            set(borrowerB, brokerKeylet.key, principalAmount),
            Sig(sfCounterpartySignature, lender),
            kInterestRate(TenthBips32(500)),  // 5%
            kPaymentTotal(12),
            loan::kPaymentInterval(loanPaymentInterval),
            loan::kGracePeriod(loanGracePeriod),
            Fee(XRP(10)));  // Sufficient fee for multi-sig transaction
        env(loanBTx);
        env.close();

        auto const loanBKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(2));

        auto loanASle = env.le(loanAKeylet);
        if (!BEAST_EXPECT(loanASle))
            return;

        // Advance time past grace period for both loans to be defaultable
        auto const loanANextDue = loanASle->at(sfNextPaymentDueDate);
        auto const loanAGrace = loanASle->at(sfGracePeriod);
        env.close(std::chrono::seconds{loanANextDue + loanAGrace + 60});

        env(manage(lender, loanAKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        // Verify Loan A is defaulted
        loanASle = env.le(loanAKeylet);
        if (!BEAST_EXPECT(loanASle))
            return;
        BEAST_EXPECT(loanASle->isFlag(lsfLoanDefault));
        BEAST_EXPECT(loanASle->at(sfPaymentRemaining) == 0);

        // Check broker state after first default (from committed ledger)
        auto brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const afterFirstDebtTotal = brokerSle->at(sfDebtTotal);
        auto const afterFirstCoverAvailable = brokerSle->at(sfCoverAvailable);

        // DebtTotal should have decreased by Loan A's debt
        BEAST_EXPECT(afterFirstDebtTotal == 50'134);

        // CoverAvailable should have decreased significantly
        BEAST_EXPECT(afterFirstCoverAvailable == 946);

        env(manage(lender, loanBKeylet.key, tfLoanDefault), Ter(tesSUCCESS));

        brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const afterSecondDebtTotal = brokerSle->at(sfDebtTotal);
        auto const afterSecondCoverAvailable = brokerSle->at(sfCoverAvailable);

        BEAST_EXPECT(afterSecondDebtTotal == 0);

        BEAST_EXPECT(afterSecondCoverAvailable == 0);
    }

    // Tests that vault withdrawals work correctly when the vault has unrealized
    // loss from an impaired loan, ensuring the invariant check properly
    // accounts for the loss.
    void
    testWithdrawReflectsUnrealizedLoss(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;

        testcase("Vault withdraw reflects sfLossUnrealized");

        // Test constants
        static constexpr std::int64_t kInitialFunding = 1'000'000;
        static constexpr std::int64_t kLenderInitialIou = 5'000'000;
        static constexpr std::int64_t kDepositorInitialIou = 1'000'000;
        static constexpr std::int64_t kBorrowerInitialIou = 100'000;
        static constexpr std::int64_t kDepositAmount = 5'000;
        static constexpr std::int64_t kPrincipalAmount = 99;
        static constexpr std::uint64_t kExpectedSharesPerDepositor = 5'000'000'000;
        static constexpr std::uint32_t kLocalPaymentInterval = 600;
        static constexpr std::uint32_t kLocalPaymentTotal = 2;

        Env env{*this, features};

        // Setup accounts
        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const depositorA{"lpA"};
        Account const depositorB{"lpB"};
        Account const borrower{"borrowerA"};

        env.fund(XRP(kInitialFunding), issuer, lender, depositorA, depositorB, borrower);
        env.close();

        // Setup trust lines
        PrettyAsset const iouAsset = issuer[iouCurrency_];
        env(trust(lender, iouAsset(10'000'000)));
        env(trust(depositorA, iouAsset(10'000'000)));
        env(trust(depositorB, iouAsset(10'000'000)));
        env(trust(borrower, iouAsset(10'000'000)));
        env.close();

        // Fund accounts with IOUs
        env(pay(issuer, lender, iouAsset(kLenderInitialIou)));
        env(pay(issuer, depositorA, iouAsset(kDepositorInitialIou)));
        env(pay(issuer, depositorB, iouAsset(kDepositorInitialIou)));
        env(pay(issuer, borrower, iouAsset(kBorrowerInitialIou)));
        env.close();

        // Create vault and broker, then add deposits from two depositors
        auto const broker = createVaultAndBroker(env, iouAsset, lender);
        Vault v{env};

        env(v.deposit({
                .depositor = depositorA,
                .id = broker.vaultKeylet().key,
                .amount = iouAsset(kDepositAmount),
            }),
            Ter(tesSUCCESS));
        env(v.deposit({
                .depositor = depositorB,
                .id = broker.vaultKeylet().key,
                .amount = iouAsset(kDepositAmount),
            }),
            Ter(tesSUCCESS));
        env.close();

        // Create a loan
        auto const sleBroker = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(sleBroker))
            return;

        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(sleBroker->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, kPrincipalAmount),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(kLocalPaymentTotal),
            kPaymentInterval(kLocalPaymentInterval),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        // Under fixCleanup3_4_0 impair requires the payment to be late.
        advancePastDueDate(env, loanKeylet);

        // Impair the loan to create unrealized loss
        env(manage(lender, loanKeylet.key, tfLoanImpair), Ter(tesSUCCESS));
        env.close();

        // Verify unrealized loss is recorded in the vault
        auto const vaultAfterImpair = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vaultAfterImpair))
            return;

        BEAST_EXPECT(
            vaultAfterImpair->at(sfLossUnrealized) == broker.asset(kPrincipalAmount).value());

        // Helper to get share balance for a depositor
        auto const shareAsset = vaultAfterImpair->at(sfShareMPTID);
        auto const getShareBalance = [&](Account const& depositor) -> std::uint64_t {
            auto const token = env.le(keylet::mptoken(shareAsset, depositor.id()));
            return token ? token->getFieldU64(sfMPTAmount) : 0;
        };

        // Verify both depositors have equal shares
        auto const sharesLpA = getShareBalance(depositorA);
        auto const sharesLpB = getShareBalance(depositorB);
        BEAST_EXPECT(sharesLpA == kExpectedSharesPerDepositor);
        BEAST_EXPECT(sharesLpB == kExpectedSharesPerDepositor);
        BEAST_EXPECT(sharesLpA == sharesLpB);

        // Helper to attempt withdrawal
        auto const attemptWithdrawShares = [&](Account const& depositor,
                                               std::uint64_t shareAmount,
                                               TER expected) {
            STAmount const shareAmt{MPTIssue{shareAsset}, Number(shareAmount)};
            env(v.withdraw(
                    {.depositor = depositor, .id = broker.vaultKeylet().key, .amount = shareAmt}),
                Ter(expected));
            env.close();
        };

        // Regression test: Both depositors should successfully withdraw despite
        // unrealized loss. Previously failed with invariant violation:
        // "withdrawal must change vault and destination balance by equal
        // amount". This was caused by sharesToAssetsWithdraw rounding down,
        // creating a mismatch where vaultDeltaAssets * -1 != destinationDelta
        // when unrealized loss exists.
        attemptWithdrawShares(depositorA, sharesLpA, tesSUCCESS);
        attemptWithdrawShares(depositorB, sharesLpB, tesSUCCESS);
    }

    void
    testServiceFeeOnBrokerDeepFreeze()
    {
        testcase << "Service Fee On Broker Deep Freeze";
        using namespace jtx;
        using namespace loan;
        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");
        auto const iou = issuer["IOU"];

        for (bool const deepFreeze : {true, false})
        {
            Env env(*this);

            auto const getCoverBalance = [&](BrokerInfo const& brokerInfo,
                                             auto const& accountField) {
                if (auto const le = env.le(keylet::loanBroker(brokerInfo.brokerID));
                    BEAST_EXPECT(le))
                {
                    auto const account = le->at(accountField);
                    if (auto const sleLine = env.le(keylet::trustLine(account, iou));
                        BEAST_EXPECT(sleLine))
                    {
                        STAmount balance = sleLine->at(sfBalance);
                        if (account > issuer.id())
                            balance.negate();
                        return balance;
                    }
                }
                return STAmount{iou};
            };

            env.fund(XRP(20'000), issuer, broker, borrower);
            env.close();

            env(trust(broker, iou(20'000'000)));
            env(pay(issuer, broker, iou(10'000'000)));
            env.close();

            auto const brokerInfo = createVaultAndBroker(env, iou, broker);

            BEAST_EXPECT(getCoverBalance(brokerInfo, sfAccount) == iou(1'000));

            auto const keylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));

            env(set(borrower, brokerInfo.brokerID, 10'000),
                Sig(sfCounterpartySignature, broker),
                kLoanServiceFee(iou(100).value()),
                kPaymentInterval(100),
                Fee(XRP(100)));
            env.close();

            env(trust(borrower, iou(20'000'000)));
            // The borrower increases their limit and acquires some IOU so
            // they can pay interest
            env(pay(issuer, borrower, iou(500)));
            env.close();

            if (auto const le = env.le(keylet::loan(keylet.key)); BEAST_EXPECT(le))
            {
                if (deepFreeze)
                {
                    env(trust(issuer, broker["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
                    env.close();
                }

                env(pay(borrower, keylet.key, iou(10'100)), Fee(XRP(100)));
                env.close();

                if (deepFreeze)
                {
                    // The fee goes to the broker pseudo-account
                    BEAST_EXPECT(getCoverBalance(brokerInfo, sfAccount) == iou(1'100));
                    BEAST_EXPECT(getCoverBalance(brokerInfo, sfOwner) == iou(8'999'000));
                }
                else
                {
                    // The fee goes to the broker account
                    BEAST_EXPECT(getCoverBalance(brokerInfo, sfOwner) == iou(8'999'100));
                    BEAST_EXPECT(getCoverBalance(brokerInfo, sfAccount) == iou(1'000));
                }
            }
        };
    }

    void
    testLoanDefaultBypassesFreeze()
    {
        testcase("LoanManage: default bypasses asset freeze");
        using namespace jtx;
        using namespace loan;
        Account const lender{"lender"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        auto const iou = issuer["IOU"];

        Env env(*this);
        env.fund(XRP(1'000), lender, issuer, borrower);
        env(trust(lender, iou(10'000'000)));
        env(pay(issuer, lender, iou(5'000'000)));
        BrokerInfo const brokerInfo{createVaultAndBroker(env, issuer["IOU"], lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        STAmount const debtMaximumRequest = brokerInfo.asset(1'000).value();

        env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
            Sig(sfCounterpartySignature, lender),
            loanSetFee);
        env.close();

        auto const loanKeylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));

        using Tp = NetClock::time_point;
        using D = NetClock::duration;

        // Get past the grace period so the loan is defaultable.
        if (auto const loan = env.le(loanKeylet); BEAST_EXPECT(loan))
        {
            env.close(Tp{D{loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod) + 1}});
        }

        // Global freeze trips the post-apply TransfersNotFrozen invariant.
        env(fset(issuer, asfGlobalFreeze));
        env.close();

        // Pre-fixCleanup3_4_0, the invariant blocks the default.
        env.disableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tecINVARIANT_FAILED));
        env.close();

        // Per XLS-0066, a default must succeed despite the freeze.
        env.enableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
    }

    // A default must bypass an MPT global lock the same way it bypasses IOU
    // freeze, including when the loan was already impaired beforehand
    // (a different defaultLoan() accounting branch than the un-impaired
    // path exercised above) and after an ordinary LoanPay was correctly
    // blocked by the same lock.
    void
    testLoanDefaultBypassesMptLockAfterImpair()
    {
        testcase("LoanManage: default bypasses MPT lock after impairment");
        using namespace jtx;
        using namespace loan;

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        Env env(*this);
        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();

        MPTTester mptt({
            .env = env,
            .issuer = issuer,
            .holders = {lender, borrower},
            .flags = tfMPTCanTransfer | tfMPTCanLock,
        });
        PrettyAsset const asset = mptt.issuanceID();
        env(pay(issuer, lender, asset(10'000'000)));
        env.close();

        BrokerInfo const brokerInfo{createVaultAndBroker(env, asset, lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        STAmount const debtMaximumRequest = brokerInfo.asset(1'000).value();
        env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
            Sig(sfCounterpartySignature, lender),
            loanSetFee);
        env.close();

        auto const loanKeylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));

        // Realize a loss via impairment before locking.
        advancePastDueDate(env, loanKeylet);
        env(manage(lender, loanKeylet.key, tfLoanImpair));
        env.close();

        // Issuer applies a global lock.
        mptt.set({.account = issuer, .flags = tfMPTLock});
        env.close();

        // An ordinary payment is correctly blocked by the lock.
        env(pay(borrower, loanKeylet.key, debtMaximumRequest), Ter(tecLOCKED));
        env.close();

        using Tp = NetClock::time_point;
        using D = NetClock::duration;
        if (auto const loan = env.le(loanKeylet); BEAST_EXPECT(loan))
        {
            env.close(Tp{D{loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod) + 1}});
        }

        // Pre-fixCleanup3_4_0 the ValidMPTTransfer invariant blocks the
        // default, mirroring the IOU path above.
        env.disableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tecINVARIANT_FAILED));
        env.close();

        // The default itself must succeed despite the lock.
        env.enableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
    }

    // The exemption must hold for an individually deep-frozen trust line, not
    // just a global freeze: deep freeze is what the original report ran into,
    // and it takes a different path through validateFrozenState (the frozen
    // flag comes off the line rather than off the issuer).
    void
    testLoanDefaultBypassesDeepFreeze()
    {
        testcase("LoanManage: default bypasses asset deep freeze");
        using namespace jtx;
        using namespace loan;
        Account const lender{"lender"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        auto const iou = issuer["IOU"];

        Env env(*this);
        env.fund(XRP(1'000), lender, issuer, borrower);
        env(trust(lender, iou(10'000'000)));
        env(pay(issuer, lender, iou(5'000'000)));
        BrokerInfo const brokerInfo{createVaultAndBroker(env, issuer["IOU"], lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        STAmount const debtMaximumRequest = brokerInfo.asset(1'000).value();

        env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
            Sig(sfCounterpartySignature, lender),
            loanSetFee);
        env.close();

        auto const loanKeylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));

        using Tp = NetClock::time_point;
        using D = NetClock::duration;

        // Get past the grace period so the loan is defaultable.
        if (auto const loan = env.le(loanKeylet); BEAST_EXPECT(loan))
        {
            env.close(Tp{D{loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod) + 1}});
        }

        // The default moves First-Loss Capital off the broker pseudo-account,
        // so that is the line to freeze.
        auto const brokerSle = env.le(brokerInfo.brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return;
        Account const brokerPseudo{"brokerPseudo", brokerSle->at(sfAccount)};

        env(trust(issuer, brokerPseudo["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
        env.close();

        // Pre-fixCleanup3_4_0, the invariant blocks the default.
        env.disableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tecINVARIANT_FAILED));
        env.close();

        // Per XLS-0066, a default must succeed despite the deep freeze.
        env.enableFeature(fixCleanup3_4_0);
        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
    }

    void
    testLoanPayBrokerOwnerMissingTrustline(FeatureBitset features)
    {
        testcase << "LoanPay Broker Owner Missing Trustline (PoC)";
        using namespace jtx;
        using namespace loan;
        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");
        auto const iou = issuer["IOU"];
        Env env(*this, features);
        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();
        // Set up trustlines and fund accounts
        env(trust(broker, iou(20'000'000)));
        env(trust(borrower, iou(20'000'000)));
        env(pay(issuer, broker, iou(10'000'000)));
        env(pay(issuer, borrower, iou(1'000)));
        env.close();
        // Create vault and broker
        auto const brokerInfo = createVaultAndBroker(env, iou, broker);
        // Create a loan first (this creates debt)
        auto const keylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
        env(set(borrower, brokerInfo.brokerID, 10'000),
            Sig(sfCounterpartySignature, broker),
            kLoanServiceFee(iou(100).value()),
            kPaymentInterval(100),
            Fee(XRP(100)));
        env.close();
        // Ensure broker has sufficient cover so brokerPayee == brokerOwner
        // We need coverAvailable >= (debtTotal * coverRateMinimum)
        // Deposit enough cover to ensure the fee goes to broker owner
        // The default coverRateMinimum is 10%, so for a 10,000 loan we need
        // at least 1,000 cover. Default cover is 1,000, so we add more to be
        // safe.
        auto const additionalCover = iou(50'000).value();
        env(loan_broker::coverDeposit(broker, brokerInfo.brokerID, STAmount{iou, additionalCover}));
        env.close();
        // Verify broker owner has a trustline
        auto const brokerTrustline = keylet::trustLine(broker, iou);
        BEAST_EXPECT(env.le(brokerTrustline) != nullptr);
        // Broker owner deletes their trustline
        // First, pay any positive balance to issuer to zero it out
        auto const brokerBalance = env.balance(broker, iou);
        env(pay(broker, issuer, brokerBalance));
        env.close();
        // Remove the trustline by setting limit to 0
        env(trust(broker, iou(0)));
        env.close();
        // Verify trustline is deleted
        BEAST_EXPECT(env.le(brokerTrustline) == nullptr);
        // Now borrower tries to make a payment
        // We should get a tesSUCCESS instead of a tecNO_LINE.
        env(pay(borrower, keylet.key, iou(10'100)), Fee(XRP(100)), Ter(tesSUCCESS));
        env.close();
        // Verify trustline is still deleted
        BEAST_EXPECT(env.le(brokerTrustline) == nullptr);
        // Verify the service fee went to the broker pseudo-account
        if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            Account const pseudo("pseudo-account", brokerSle->at(sfAccount));
            auto const balance = env.balance(pseudo, iou);
            // 1,000 default + 50,000 extra + 100 service fee from LoanPay
            BEAST_EXPECTS(balance == iou(51'100), to_string(json::Value(balance)));
        }
    }

    void
    testLoanPayBrokerOwnerUnauthorizedMPT(FeatureBitset features)
    {
        testcase << "LoanPay Broker Owner MPT unauthorized";
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        Env env{*this, features};
        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});

        PrettyAsset const mpt{mptt.issuanceID()};

        // Authorize broker and borrower
        mptt.authorize({.account = broker});
        mptt.authorize({.account = borrower});

        env.close();

        // Fund accounts
        env(pay(issuer, broker, mpt(10'000'000)));
        env(pay(issuer, borrower, mpt(1'000)));
        env.close();

        // Create vault and broker
        auto const brokerInfo = createVaultAndBroker(env, mpt, broker);
        // Create a loan first (this creates debt)
        auto const keylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
        env(set(borrower, brokerInfo.brokerID, 10'000),
            Sig(sfCounterpartySignature, broker),
            kLoanServiceFee(mpt(100).value()),
            kPaymentInterval(100),
            Fee(XRP(100)));
        env.close();
        // Ensure broker has sufficient cover so brokerPayee == brokerOwner
        // We need coverAvailable >= (debtTotal * coverRateMinimum)
        // Deposit enough cover to ensure the fee goes to broker owner
        // The default coverRateMinimum is 10%, so for a 10,000 loan we need
        // at least 1,000 cover. Default cover is 1,000, so we add more to be
        // safe.
        auto const additionalCover = mpt(50'000).value();
        env(loan_broker::coverDeposit(broker, brokerInfo.brokerID, STAmount{mpt, additionalCover}));
        env.close();
        // Verify broker owner is authorized
        auto const brokerMpt = keylet::mptoken(mptt.issuanceID(), broker);
        BEAST_EXPECT(env.le(brokerMpt) != nullptr);
        // Broker owner unauthorizes.
        // First, pay any positive balance to issuer to zero it out
        auto const brokerBalance = env.balance(broker, mpt);
        env(pay(broker, issuer, brokerBalance));
        env.close();
        // Then, unauthorize the MPT.
        mptt.authorize({.account = broker, .flags = tfMPTUnauthorize});
        env.close();
        // Verify the MPT is unauthorized.
        BEAST_EXPECT(env.le(brokerMpt) == nullptr);
        // Now borrower tries to make a payment
        // We should get a tesSUCCESS instead of a tecNO_AUTH.
        env(pay(borrower, keylet.key, mpt(10'100)), Fee(XRP(100)), Ter(tesSUCCESS));
        env.close();
        // Verify the MPT is still unauthorized.
        BEAST_EXPECT(env.le(brokerMpt) == nullptr);
        // Verify the service fee went to the broker pseudo-account
        if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            Account const pseudo("pseudo-account", brokerSle->at(sfAccount));
            auto const balance = env.balance(pseudo, mpt);
            // 1,000 default + 50,000 extra + 100 service fee from LoanPay
            BEAST_EXPECTS(balance == mpt(51'100), to_string(json::Value(balance)));
        }
    }

    struct FrozenPayeeLoan
    {
        BrokerInfo brokerInfo;
        Keylet loanKeylet;
        jtx::Account pseudo;
    };

    // Creates a 12-payment loan whose broker owner can't take the fee, so the broker
    // pseudo-account is the payee, then deep freezes (IOU) or locks (MPT) that pseudo-account.
    // With withFee, the management fee is the only fee on the loan, and it is charged on interest.
    std::optional<FrozenPayeeLoan>
    createLoanWithFrozenBrokerPseudoAccount(
        jtx::Env& env,
        jtx::Account const& issuer,
        jtx::Account const& broker,
        jtx::Account const& borrower,
        bool isMpt,
        bool withFee)
    {
        using namespace jtx;
        using namespace loan;

        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();

        std::optional<MPTTester> mptt;
        PrettyAsset const asset = [&] -> PrettyAsset {
            if (isMpt)
            {
                mptt.emplace(env, issuer, kMptInitNoFund);
                mptt->create({.flags = tfMPTCanTransfer | tfMPTCanLock});
                mptt->authorize({.account = broker});
                mptt->authorize({.account = borrower});
                return mptt->issuanceID();
            }
            auto const iou = issuer["IOU"];
            env(trust(broker, iou(20'000'000)));
            env(trust(borrower, iou(20'000'000)));
            return iou;
        }();
        env.close();
        env(pay(issuer, broker, asset(10'000'000)));
        env(pay(issuer, borrower, asset(1'000)));
        env.close();

        auto const brokerInfo = createVaultAndBroker(
            env,
            asset,
            broker,
            {
                .coverDeposit = 5'000,
                .managementFeeRate = withFee ? TenthBips16{10'000} : TenthBips16{0},
            });
        auto const loanKeylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
        env(set(borrower, brokerInfo.brokerID, 10'000),
            Sig(sfCounterpartySignature, broker),
            kInterestRate(TenthBips32{10'000}),
            kPaymentTotal(12),
            kPaymentInterval(2'592'000),
            Fee(XRP(100)));
        env.close();

        auto const brokerSle = env.le(brokerInfo.brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return std::nullopt;
        Account const pseudo("pseudo-account", brokerSle->at(sfAccount));

        // Keep the fee away from the owner, then freeze the pseudo-account.
        if (mptt)
        {
            env(pay(broker, issuer, env.balance(broker, asset)));
            mptt->authorize({.account = broker, .flags = tfMPTUnauthorize});
            mptt->set({.holder = pseudo, .flags = tfMPTLock});
        }
        else
        {
            env(trust(issuer, broker["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
            env(trust(issuer, pseudo["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
        }
        env.close();

        return FrozenPayeeLoan{
            .brokerInfo = brokerInfo,
            .loanKeylet = loanKeylet,
            .pseudo = pseudo,
        };
    }

    // When the broker owner can't take the fee, the broker pseudo-account is the payee. A deep
    // frozen (IOU) or locked (MPT) pseudo-account must block the payment only if a fee would
    // actually reach it; before fixLendingProtocolV1_2 it blocked every payment.
    void
    testLoanPayFrozenBrokerPseudoAccount(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        for (bool const isMpt : {false, true})
        {
            for (bool const withFee : {false, true})
            {
                testcase << "LoanPay frozen broker pseudo-account " << (isMpt ? "MPT" : "IOU")
                         << (withFee ? " with fee" : " without fee");

                Env env{*this, features};
                auto const setup = createLoanWithFrozenBrokerPseudoAccount(
                    env, issuer, broker, borrower, isMpt, withFee);
                if (!setup)
                    continue;
                auto const& [brokerInfo, loanKeylet, pseudo] = *setup;
                auto const& asset = brokerInfo.asset;

                auto const paymentRemaining = [&] {
                    return getCurrentState(env, brokerInfo, loanKeylet).paymentRemaining;
                };
                auto const coverAvailable = [&] {
                    auto const sle = env.le(brokerInfo.brokerKeylet());
                    return BEAST_EXPECT(sle) ? Number{sle->at(sfCoverAvailable)} : Number{};
                };
                auto const assetsAvailable = [&] {
                    auto const sle = env.le(brokerInfo.vaultKeylet());
                    return BEAST_EXPECT(sle) ? Number{sle->at(sfAssetsAvailable)} : Number{};
                };

                auto const paymentRemainingBefore = paymentRemaining();
                auto const coverAvailableBefore = coverAvailable();
                auto const assetsAvailableBefore = assetsAvailable();
                auto const pseudoBalanceBefore = env.balance(pseudo, asset);
                auto const ownerBalanceBefore = env.balance(broker, asset);

                bool const blocked = withFee || !features[fixLendingProtocolV1_2];
                TER const frozen = isMpt ? TER{tecLOCKED} : TER{tecFROZEN};
                env(pay(borrower, loanKeylet.key, asset(1'000)),
                    Fee(XRP(100)),
                    Ter(blocked ? frozen : TER{tesSUCCESS}));
                env.close();

                BEAST_EXPECT(paymentRemaining() == paymentRemainingBefore - (blocked ? 0 : 1));
                BEAST_EXPECT(
                    blocked ? assetsAvailable() == assetsAvailableBefore
                            : assetsAvailable() > assetsAvailableBefore);
                BEAST_EXPECT(coverAvailable() == coverAvailableBefore);
                BEAST_EXPECT(env.balance(pseudo, asset) == pseudoBalanceBefore);
                BEAST_EXPECT(env.balance(broker, asset) == ownerBalanceBefore);
                BEAST_EXPECT(isDeepFrozen(*env.current(), pseudo.id(), asset));
            }
        }
    }

    // An overdue payment without tfLoanLatePayment fails in the payment computation with
    // tecEXPIRED. Before fixLendingProtocolV1_2 the frozen pseudo-account payee is checked first
    // and the payment fails with tecFROZEN (IOU) or tecLOCKED (MPT); afterwards the payee is
    // checked only once a nonzero fee is known, so the payment fails with tecEXPIRED. The late
    // payment that follows carries a fee, so it fails on the frozen payee either way.
    void
    testLoanPayOverdueFrozenBrokerPseudoAccount(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        for (bool const isMpt : {false, true})
        {
            testcase << "LoanPay overdue frozen broker pseudo-account " << (isMpt ? "MPT" : "IOU");

            Env env{*this, features};
            auto const setup =
                createLoanWithFrozenBrokerPseudoAccount(env, issuer, broker, borrower, isMpt, true);
            if (!setup)
                continue;
            auto const& [brokerInfo, loanKeylet, pseudo] = *setup;
            auto const& asset = brokerInfo.asset;

            using Tp = NetClock::time_point;
            using D = NetClock::duration;

            // Move past the due date so the payment is overdue.
            if (auto const loan = env.le(loanKeylet); BEAST_EXPECT(loan))
                env.close(Tp{D{loan->at(sfNextPaymentDueDate) + 1}});

            auto const loanBefore = env.le(loanKeylet);
            auto const vaultBefore = env.le(brokerInfo.vaultKeylet());
            auto const brokerBefore = env.le(brokerInfo.brokerKeylet());
            if (!BEAST_EXPECT(loanBefore && vaultBefore && brokerBefore))
                continue;
            auto const pseudoBalanceBefore = env.balance(pseudo, asset);
            auto const ownerBalanceBefore = env.balance(broker, asset);

            auto const expectUnchanged = [&] {
                auto const loanAfter = env.le(loanKeylet);
                auto const vaultAfter = env.le(brokerInfo.vaultKeylet());
                auto const brokerAfter = env.le(brokerInfo.brokerKeylet());
                BEAST_EXPECT(loanAfter && *loanAfter == *loanBefore);
                BEAST_EXPECT(vaultAfter && *vaultAfter == *vaultBefore);
                BEAST_EXPECT(brokerAfter && *brokerAfter == *brokerBefore);
                BEAST_EXPECT(env.balance(pseudo, asset) == pseudoBalanceBefore);
                BEAST_EXPECT(env.balance(broker, asset) == ownerBalanceBefore);
            };

            TER const frozen = isMpt ? TER{tecLOCKED} : TER{tecFROZEN};
            env(pay(borrower, loanKeylet.key, asset(1'000)),
                Fee(XRP(100)),
                Ter(features[fixLendingProtocolV1_2] ? TER{tecEXPIRED} : frozen));
            env.close();
            expectUnchanged();

            env(pay(borrower, loanKeylet.key, asset(1'000), tfLoanLatePayment),
                Fee(XRP(100)),
                Ter(frozen));
            env.close();
            expectUnchanged();
        }
    }

    // On a FixedPrecision vault the fee paid to the pseudo-account is floored to the cover scale.
    // LoanBrokerCoverDeposit keeps CoverAvailable within the Open limit (9e9 at the default base
    // scale of -6), but fees are not capped, so a large fee can push it to 1e10, where the cover
    // grid is 1e-5. A 1e-6 service fee then rounds to zero, and a deep frozen pseudo-account must
    // not block the payment. The scenario relies on LoanPay fee credits taking CoverAvailable past
    // the deposit-time Open limit; if that inflow is ever capped, the big-fee payment will fail and
    // this test should be removed, since the state would no longer be reachable.
    void
    testLoanPayFrozenBrokerPseudoAccountFeeRoundsToZero(FeatureBitset features)
    {
        testcase << "LoanPay frozen broker pseudo-account, fee rounds to zero at cover scale";

        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        Env env{*this, features};
        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();

        auto const iou = issuer["IOU"];
        env(trust(broker, iou(20'000'000'000)));
        env(trust(borrower, iou(20'000'000'000)));
        env.close();
        env(pay(issuer, broker, iou(10'000'000'000)));
        env(pay(issuer, borrower, iou(2'000'000'000)));
        env.close();

        auto const brokerInfo = createVaultAndBroker(
            env,
            iou,
            broker,
            {
                .coverDeposit = 0,
                .managementFeeRate = TenthBips16{0},
                .vaultScale = 6,
            });
        env(loan_broker::coverDeposit(broker, brokerInfo.brokerID, iou(9'000'000'000)));
        env.close();

        auto const createLoan = [&](STAmount const& serviceFee) {
            env(set(borrower, brokerInfo.brokerID, 10'000),
                Sig(sfCounterpartySignature, broker),
                kLoanServiceFee(serviceFee),
                kInterestRate(TenthBips32{10'000}),
                kPaymentTotal(12),
                kPaymentInterval(2'592'000),
                Fee(XRP(100)));
        };
        auto const bigFeeLoan = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
        createLoan(iou(1'000'000'000).value());
        auto const smallFeeLoan = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(2));
        createLoan(iou(0.000001).value());
        env.close();

        // The fee is nonzero at loan scale; only the cover scale rounds it away.
        if (auto const loanSle = env.le(smallFeeLoan); BEAST_EXPECT(loanSle))
            BEAST_EXPECT(Number{loanSle->at(sfLoanServiceFee)} == iou(0.000001).number());

        auto const brokerSle = env.le(brokerInfo.brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return;
        Account const pseudo("pseudo-account", brokerSle->at(sfAccount));

        auto const coverAvailable = [&] {
            auto const sle = env.le(brokerInfo.brokerKeylet());
            return BEAST_EXPECT(sle) ? Number{sle->at(sfCoverAvailable)} : Number{};
        };
        auto const assetsAvailable = [&] {
            auto const sle = env.le(brokerInfo.vaultKeylet());
            return BEAST_EXPECT(sle) ? Number{sle->at(sfAssetsAvailable)} : Number{};
        };

        // Keep the fees away from the owner. The big fee moves CoverAvailable to the 1e-5 grid.
        env(trust(issuer, broker["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
        env.close();
        env(pay(borrower, bigFeeLoan.key, iou(1'000'001'000)), Fee(XRP(100)));
        env.close();
        BEAST_EXPECT(coverAvailable() == Number{10'000'000'000});

        env(trust(issuer, pseudo["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
        env.close();

        auto const paymentRemainingBefore =
            getCurrentState(env, brokerInfo, smallFeeLoan).paymentRemaining;
        auto const coverAvailableBefore = coverAvailable();
        auto const assetsAvailableBefore = assetsAvailable();
        auto const pseudoBalanceBefore = env.balance(pseudo, iou);
        auto const ownerBalanceBefore = env.balance(broker, iou);

        bool const blocked = !features[fixLendingProtocolV1_2];
        env(pay(borrower, smallFeeLoan.key, iou(1'000)),
            Fee(XRP(100)),
            Ter(blocked ? TER{tecFROZEN} : TER{tesSUCCESS}));
        env.close();

        BEAST_EXPECT(
            getCurrentState(env, brokerInfo, smallFeeLoan).paymentRemaining ==
            paymentRemainingBefore - (blocked ? 0 : 1));
        BEAST_EXPECT(
            blocked ? assetsAvailable() == assetsAvailableBefore
                    : assetsAvailable() > assetsAvailableBefore);
        BEAST_EXPECT(coverAvailable() == coverAvailableBefore);
        BEAST_EXPECT(env.balance(pseudo, iou) == pseudoBalanceBefore);
        BEAST_EXPECT(env.balance(broker, iou) == ownerBalanceBefore);
    }

    void
    testLoanPayBrokerOwnerNoPermissionedDomainMPT(FeatureBitset features)
    {
        testcase << "LoanPay Broker Owner without permissioned domain of the MPT";
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        Env env{*this, features};
        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();

        auto credType = "credential1";

        pdomain::Credentials const credentials1 = {{.issuer = issuer, .credType = credType}};
        env(pdomain::setTx(issuer, credentials1));
        env.close();

        auto domainID = pdomain::getNewDomain(env.meta());

        env(credentials::create(broker, issuer, credType));
        env(credentials::accept(broker, issuer, credType));
        env.close();

        env(credentials::create(borrower, issuer, credType));
        env(credentials::accept(borrower, issuer, credType));
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({
            .flags = tfMPTCanClawback | tfMPTRequireAuth | tfMPTCanTransfer | tfMPTCanLock,
            .domainID = domainID,
        });

        PrettyAsset const mpt{mptt.issuanceID()};

        // Authorize broker and borrower
        mptt.authorize({.account = broker});
        mptt.authorize({.account = borrower});

        env.close();

        // Fund accounts
        env(pay(issuer, broker, mpt(10'000'000)));
        env(pay(issuer, borrower, mpt(1'000)));
        env.close();

        // Create vault and broker
        auto const brokerInfo = createVaultAndBroker(env, mpt, broker);
        // Create a loan first (this creates debt)
        auto const keylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
        env(set(borrower, brokerInfo.brokerID, 10'000),
            Sig(sfCounterpartySignature, broker),
            kLoanServiceFee(mpt(100).value()),
            kPaymentInterval(100),
            Fee(XRP(100)));
        env.close();
        // Ensure broker has sufficient cover so brokerPayee == brokerOwner
        // We need coverAvailable >= (debtTotal * coverRateMinimum)
        // Deposit enough cover to ensure the fee goes to broker owner
        // The default coverRateMinimum is 10%, so for a 10,000 loan we need
        // at least 1,000 cover. Default cover is 1,000, so we add more to be
        // safe.
        auto const additionalCover = mpt(50'000).value();
        env(loan_broker::coverDeposit(broker, brokerInfo.brokerID, STAmount{mpt, additionalCover}));
        env.close();
        // Verify broker owner is authorized
        auto const brokerMpt = keylet::mptoken(mptt.issuanceID(), broker);
        BEAST_EXPECT(env.le(brokerMpt) != nullptr);
        // Remove the credentials for the Broker owner.
        // First, pay any positive balance to issuer to zero it out
        auto const brokerBalance = env.balance(broker, mpt);
        env(pay(broker, issuer, brokerBalance));
        env.close();

        env(credentials::deleteCred(broker, broker, issuer, credType));
        env.close();

        // Make sure the broker is not authorized to hold the MPT after we
        // deleted the credentials
        env(pay(issuer, broker, mpt(1'000)), Ter(tecNO_AUTH));

        // Now borrower tries to make a payment
        // We should get a tesSUCCESS instead of a tecNO_AUTH.
        env(pay(borrower, keylet.key, mpt(10'100)), Fee(XRP(100)), Ter(tesSUCCESS));
        env.close();
        // Verify broker is still not authorized
        env(pay(issuer, broker, mpt(1'000)), Ter(tecNO_AUTH));
        // Verify the service fee went to the broker pseudo-account
        if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            Account const pseudo("pseudo-account", brokerSle->at(sfAccount));
            auto const balance = env.balance(pseudo, mpt);
            // 1,000 default + 50,000 extra + 100 service fee from LoanPay
            BEAST_EXPECTS(balance == mpt(51'100), to_string(json::Value(balance)));
        }
    }

    void
    testLoanSetBrokerOwnerNoPermissionedDomainMPT(FeatureBitset features)
    {
        testcase << "LoanSet Broker Owner without permissioned domain of the MPT";
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const borrower("borrower");
        Account const broker("broker");

        Env env{*this, features};
        env.fund(XRP(20'000), issuer, broker, borrower);
        env.close();

        auto credType = "credential1";

        pdomain::Credentials const credentials1{{.issuer = issuer, .credType = credType}};
        env(pdomain::setTx(issuer, credentials1));
        env.close();

        auto domainID = pdomain::getNewDomain(env.meta());

        // Add credentials for the broker and borrower
        env(credentials::create(broker, issuer, credType));
        env(credentials::accept(broker, issuer, credType));
        env.close();

        env(credentials::create(borrower, issuer, credType));
        env(credentials::accept(borrower, issuer, credType));
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({
            .flags = tfMPTCanClawback | tfMPTRequireAuth | tfMPTCanTransfer | tfMPTCanLock,
            .domainID = domainID,
        });

        PrettyAsset const mpt{mptt.issuanceID()};

        // Authorize broker and borrower
        mptt.authorize({.account = broker});
        mptt.authorize({.account = borrower});
        env.close();

        // Fund accounts
        env(pay(issuer, broker, mpt(10'000'000)));
        env(pay(issuer, borrower, mpt(1'000)));
        env.close();

        // Create vault and broker
        auto const brokerInfo = createVaultAndBroker(env, mpt, broker);

        // Remove the credentials for the Broker owner.
        // Clear the balance first.
        auto const brokerBalance = env.balance(broker, mpt);
        env(pay(broker, issuer, brokerBalance));
        env.close();
        // Delete the credentials
        env(credentials::deleteCred(broker, broker, issuer, credType));
        env.close();

        // The loan has no origination fee, so nothing reaches the broker owner
        // here; the service fee is paid later and LoanPay reroutes it to the
        // broker pseudo-account.
        // Pre-fixLendingProtocolV1_2: the owner's authorization was checked anyway.
        bool const fixLending12Enabled = features[fixLendingProtocolV1_2];
        auto const sleBroker = env.le(keylet::loanBroker(brokerInfo.brokerID));
        if (!BEAST_EXPECT(sleBroker))
            return;
        auto const loanKeylet =
            keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(sleBroker->at(sfLoanSequence)));

        env(set(borrower, brokerInfo.brokerID, 10'000),
            Sig(sfCounterpartySignature, broker),
            kLoanServiceFee(mpt(100).value()),
            kPaymentInterval(100),
            Fee(XRP(100)),
            Ter(fixLending12Enabled ? TER{tesSUCCESS} : TER{tecNO_AUTH}));
        env.close();

        BEAST_EXPECT(static_cast<bool>(env.le(loanKeylet)) == fixLending12Enabled);
    }

    // LoanSet checks the freeze state of the broker pseudo-account and of the broker owner. A deep
    // frozen (IOU) or locked (MPT) account always blocks the loan, and under
    // fixLendingProtocolV1_2 a regular freeze blocks it too.
    void
    testLoanSetFrozenBroker(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        Account const issuer("issuer");
        Account const lender("lender");
        Account const borrower("borrower");

        enum class Freeze { Regular, Deep, MptLock };
        struct Case
        {
            char const* name;
            Freeze freeze;
            bool owner;
        };

        for (auto const& c : {
                 Case{.name = "pseudo, regular freeze", .freeze = Freeze::Regular, .owner = false},
                 Case{.name = "pseudo, deep freeze", .freeze = Freeze::Deep, .owner = false},
                 Case{.name = "pseudo, MPT lock", .freeze = Freeze::MptLock, .owner = false},
                 Case{.name = "owner, regular freeze", .freeze = Freeze::Regular, .owner = true},
                 Case{.name = "owner, deep freeze", .freeze = Freeze::Deep, .owner = true},
                 Case{.name = "owner, MPT lock", .freeze = Freeze::MptLock, .owner = true},
             })
        {
            testcase << "LoanSet frozen broker: " << c.name;

            Env env{*this, features};
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env.close();

            bool const isMpt = c.freeze == Freeze::MptLock;
            std::optional<MPTTester> mptt;
            PrettyAsset const asset = [&] -> PrettyAsset {
                if (isMpt)
                {
                    mptt.emplace(env, issuer, kMptInitNoFund);
                    mptt->create({.flags = tfMPTCanTransfer | tfMPTCanLock});
                    mptt->authorize({.account = lender});
                    mptt->authorize({.account = borrower});
                    return mptt->issuanceID();
                }
                auto const iou = issuer["IOU"];
                env(trust(lender, iou(20'000'000)));
                env(trust(borrower, iou(20'000'000)));
                return iou;
            }();
            env.close();
            env(pay(issuer, lender, asset(10'000'000)));
            env.close();

            auto const brokerInfo = createVaultAndBroker(env, asset, lender);
            auto const brokerSle = env.le(brokerInfo.brokerKeylet());
            if (!BEAST_EXPECT(brokerSle))
                continue;
            Account const pseudo("pseudo-account", brokerSle->at(sfAccount));
            Account const& target = c.owner ? lender : pseudo;

            switch (c.freeze)
            {
                case Freeze::Regular:
                    env(trust(issuer, target["IOU"](0), tfSetFreeze));
                    break;
                case Freeze::Deep:
                    env(trust(issuer, target["IOU"](0), tfSetFreeze | tfSetDeepFreeze));
                    break;
                case Freeze::MptLock:
                    if (mptt)
                        mptt->set({.holder = target, .flags = tfMPTLock});
                    break;
            }
            env.close();

            TER const frozen = isMpt ? TER{tecLOCKED} : TER{tecFROZEN};
            bool const blocked = c.freeze != Freeze::Regular || features[fixLendingProtocolV1_2];
            auto const loanKeylet = keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(1));
            env(set(borrower, brokerInfo.brokerID, asset(1'000).value()),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(blocked ? frozen : TER{tesSUCCESS}));
            env.close();

            BEAST_EXPECT(blocked == !env.le(loanKeylet));
        }
    }

    void
    runAmendmentIndependent()
    {
        testServiceFeeOnBrokerDeepFreeze();
        testLoanDefaultBypassesFreeze();
        testLoanDefaultBypassesDeepFreeze();
        testLoanDefaultBypassesMptLockAfterImpair();
    }

    // Tests run under each entry in amendmentCombinations().
    void
    runAmendmentSensitive(FeatureBitset features)
    {
        testSequentialFLCDepletion(features);
        testWithdrawReflectsUnrealizedLoss(features);
        testLoanPayBrokerOwnerMissingTrustline(features);
        testLoanPayBrokerOwnerUnauthorizedMPT(features);
        testLoanPayBrokerOwnerNoPermissionedDomainMPT(features);
        testLoanSetBrokerOwnerNoPermissionedDomainMPT(features);
    }

public:
    void
    run() override
    {
        runAmendmentIndependent();
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            runAmendmentSensitive(features);
        // Legacy vaults with and without the fixCleanup3_4_0 payee auth changes, and
        // FixedPrecision vaults, where the broker fee is rounded to the cover scale before the
        // zero check. testLoanPayFrozenBrokerPseudoAccountFeeRoundsToZero has a nonzero fee that
        // rounds to zero there.
        auto const fixedPrecision = all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3;
        for (auto const& base : {all_, all_ - fixCleanup3_4_0, fixedPrecision})
        {
            for (auto const& features : {base, base - fixLendingProtocolV1_2})
            {
                testLoanPayFrozenBrokerPseudoAccount(features);
                testLoanPayOverdueFrozenBrokerPseudoAccount(features);
                testLoanSetFrozenBroker(features);
            }
        }
        for (auto const& features : {fixedPrecision, fixedPrecision - fixLendingProtocolV1_2})
            testLoanPayFrozenBrokerPseudoAccountFeeRoundsToZero(features);
    }
};

BEAST_DEFINE_TESTSUITE(LoanCoverFreezeAuth, tx, xrpl);

}  // namespace xrpl::test
