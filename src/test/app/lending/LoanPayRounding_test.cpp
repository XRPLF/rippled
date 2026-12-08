#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace xrpl::test {

// LoanPay with IOU amounts that round away on the payer's trust line. Each payment is accepted
// and books what release builds book; the Debug checks in LoanPay::doApply, makeRegularPayment,
// tryOverpayment, computeLatePayment and computeFullPayment must agree with that.
class LoanPayRounding_test : public beast::unit_test::Suite
{
    jtx::Account const issuer_{"issuer"};
    jtx::Account const lender_{"lender"};
    jtx::Account const depositor_{"depositor"};
    jtx::Account const borrower_{"borrower"};

    // LoanSet refuses fees this large under fixLendingProtocolV1_2, so these loans are created on a
    // CashBasis vault before the fix, as on the network. (A FixedPrecision vault created under
    // LendingProtocolV1_3 without the fix would also take them; that case is not run here.)
    static FeatureBitset
    preFix()
    {
        return withoutFixedPrecision(jtx::testableAmendments());
    }

    // Enables fixLendingProtocolV1_2 on a loan created without it.
    static void
    enableFix(jtx::Env& env)
    {
        env.enableFeature(fixLendingProtocolV1_2);
        env.close();
    }

    struct LoanArgs
    {
        bool issuerIsLender = false;
        Number borrowerBalance{0};
        Number deposit;
        Number principal;
        Number serviceFee;
        std::uint32_t paymentTotal = 1;
        std::optional<std::uint8_t> scale;
        TenthBips32 interestRate{0};
        TenthBips16 managementFeeRate{0};
        std::uint32_t loanFlags = 0;
        Number latePaymentFee{0};
        TenthBips32 lateInterestRate{0};
        Number closePaymentFee{0};
        std::uint32_t paymentInterval = 3600;
    };

    struct LoanKeys
    {
        Keylet vault;
        Keylet loan;
    };

    jtx::Account const&
    lender(LoanArgs const& args) const
    {
        return args.issuerIsLender ? issuer_ : lender_;
    }

    // Funds the accounts, creates a vault and broker owned by the lender, and a zero-interest
    // loan to the borrower. The issuer extends credit to the borrower, so the borrower can pay
    // more than it holds.
    LoanKeys
    createLoan(jtx::Env& env, LoanArgs const& args)
    {
        using namespace jtx;
        PrettyAsset const usd = issuer_["USD"];
        Account const& owner = lender(args);

        env.fund(XRP(1'000'000), issuer_, lender_, depositor_, borrower_);
        env.close();
        env(fset(issuer_, asfDefaultRipple));
        STAmount const limit{issuer_["USD"].issue(), Number{1, 30}};
        for (auto const& account : {lender_, depositor_, borrower_})
            env(trust(account, limit));
        env(trust(issuer_, STAmount{borrower_["USD"].issue(), Number{1, 30}}));
        env.close();
        env(pay(issuer_, depositor_, usd(args.deposit)));
        if (args.borrowerBalance != beast::kZero)
            env(pay(issuer_, borrower_, usd(args.borrowerBalance)));
        env.close();

        Vault const vault{env};
        auto [tx, vaultKeylet, subscriptionDate] = vault.createClosedEnded({
            .owner = owner,
            .asset = usd,
            .subscriptionOffset = std::chrono::seconds{60},
            .investmentWindow = std::chrono::seconds{1'000'000},
        });
        if (args.scale)
            tx[sfScale] = *args.scale;
        env(tx);
        env.close();
        env(vault.deposit(
            {.depositor = depositor_, .id = vaultKeylet.key, .amount = usd(args.deposit)}));
        env.close();
        vault.closePastSubscription(subscriptionDate);

        auto const brokerKeylet =
            keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        env(loan_broker::set(owner, vaultKeylet.key),
            loan_broker::kManagementFeeRate(args.managementFeeRate));
        env.close();

        auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
        env(loan::set(borrower_, brokerKeylet.key, args.principal, args.loanFlags),
            loan::kLatePaymentFee(args.latePaymentFee),
            loan::kLateInterestRate(args.lateInterestRate),
            loan::kClosePaymentFee(args.closePaymentFee),
            loan::kInterestRate(args.interestRate),
            loan::kLoanServiceFee(args.serviceFee),
            loan::kPaymentInterval(args.paymentInterval),
            loan::kGracePeriod(60),
            loan::kPaymentTotal(args.paymentTotal),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        return {.vault = vaultKeylet, .loan = loanKeylet};
    }

    void
    expectPaidOff(jtx::Env& env, LoanKeys const& keys, Number const& vaultAssets)
    {
        auto const loan = env.le(keys.loan);
        auto const vault = env.le(keys.vault);
        if (!BEAST_EXPECT(loan && vault))
            return;
        BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == beast::kZero);
        BEAST_EXPECT(vault->at(sfAssetsAvailable) == vaultAssets);
        BEAST_EXPECT(vault->at(sfAssetsTotal) == vaultAssets);
    }

    // The issuer owns the vault and the broker, so the fee goes to the issuer. The payer is then
    // debited twice, once for the principal routed to the vault and once for the fee. Each debit
    // is under half a unit of the 2e19 balance and rounds away, while the vault is credited.
    void
    testIssuerFeeDebitsRoundAway()
    {
        testcase("Issuer broker: each debit rounds away");
        using namespace jtx;
        Env env{*this, testableAmendments()};
        PrettyAsset const usd = issuer_["USD"];
        LoanArgs const args{
            .issuerIsLender = true,
            .borrowerBalance = Number{2, 19},
            .deposit = Number{1'000'000},
            .principal = Number{5'004},
            .serviceFee = Number{5'004},
            .scale = std::nullopt,
        };
        auto const keys = createLoan(env, args);
        BEAST_EXPECT(env.balance(borrower_, usd) == usd(args.borrowerBalance));

        env(loan::pay(borrower_, keys.loan.key, usd(Number{10'008}).value()));
        env.close();

        BEAST_EXPECT(env.balance(borrower_, usd) == usd(args.borrowerBalance));
        expectPaidOff(env, keys, args.deposit);
    }

    // The payer is debited once, for the sum of the vault and broker credits. That sum,
    // 10000000000000004, needs 17 digits and is debited as 1e16, while each payee is credited
    // exactly. The 4 units are below one unit of the debit but above the payer's own unit.
    void
    testRoundedTotalDebit()
    {
        testcase("Third-party broker: the total debit rounds");
        using namespace jtx;
        Env env{*this, preFix()};
        PrettyAsset const usd = issuer_["USD"];
        Number const principal{5'000'000'000'000'002LL};
        LoanArgs const args{
            .deposit = Number{7, 15},
            .principal = principal,
            .serviceFee = principal,
            .scale = 0,
        };
        auto const keys = createLoan(env, args);
        // Leave the borrower 5e15, so its balance has a unit of 1 before and after the payment.
        // It ends negative on credit the issuer extended.
        env(pay(borrower_, issuer_, usd(2)));
        env.close();
        BEAST_EXPECT(env.balance(borrower_, usd) == usd(Number{5, 15}));
        BEAST_EXPECT(getVaultVersion(env.le(keys.vault)) == VaultVersion::CashBasis);
        enableFix(env);

        env(loan::pay(borrower_, keys.loan.key, usd(Number{10'000'000'000'000'010LL}).value()));
        env.close();

        BEAST_EXPECT(env.balance(borrower_, usd) == usd(Number{-5, 15}));
        BEAST_EXPECT(env.balance(lender_, usd) == usd(principal));
        expectPaidOff(env, keys, args.deposit);
    }

    // Two instalments of 4.5 with a service fee of 50000000000.00001 each, paid at once. Each
    // fee is on the loan scale; their sum needs 17 digits.
    void
    testFeeSumNeedsSeventeenDigits()
    {
        testcase("Fees of several instalments need 17 digits");
        using namespace jtx;
        // Paid without the fix: with it, LoanPay stops after the first instalment.
        Env env{*this, preFix()};
        PrettyAsset const usd = issuer_["USD"];
        LoanArgs const args{
            .borrowerBalance = Number{150'000'000'000LL},
            .deposit = Number{1'000},
            .principal = Number{9},
            .serviceFee = Number{5'000'000'000'000'001LL, -5},
            .paymentTotal = 2,
            .scale = std::nullopt,
        };
        auto const keys = createLoan(env, args);

        env(loan::pay(borrower_, keys.loan.key, usd(Number{100'000'000'010LL}).value()));
        env.close();

        // The fee is credited and debited rounded to 16 digits.
        BEAST_EXPECT(env.balance(lender_, usd) == usd(Number{100'000'000'000LL}));
        BEAST_EXPECT(env.balance(borrower_, usd) == usd(Number{50'000'000'000LL}));
        expectPaidOff(env, keys, args.deposit);
    }

    // A service fee of 1e11 and a management fee below one unit of it. Each is on the loan
    // scale; their sum needs more than 16 digits.
    void
    testServiceAndManagementFeeNeedSeventeenDigits()
    {
        testcase("Service and management fee need 17 digits");
        using namespace jtx;
        Env env{*this, preFix()};
        PrettyAsset const usd = issuer_["USD"];
        LoanArgs const args{
            .borrowerBalance = Number{200'000'000'000LL},
            .deposit = Number{1'000},
            .principal = Number{1'000},
            .serviceFee = Number{100'000'000'000LL},
            .scale = std::nullopt,
            .interestRate = TenthBips32{10'000},
            .managementFeeRate = TenthBips16{10'000},
        };
        auto const keys = createLoan(env, args);
        auto const loan = env.le(keys.loan);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfManagementFeeOutstanding) > beast::kZero);
        BEAST_EXPECT(loan->at(sfManagementFeeOutstanding) < Number{1});
        enableFix(env);

        env(loan::pay(borrower_, keys.loan.key, usd(Number{100'000'002'000LL}).value()));
        env.close();
        BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == 0);
    }

    // A service fee far above the loan's value: an installment plus the fee needs more digits than
    // a Number holds, so summed with the fee the parts of a payment can differ from its total in
    // the last digit. A CashBasis vault aborted a Debug build on the check that the parts add up.
    // A FixedPrecision vault refuses such a fee at LoanSet. Paid without the fix: with it, LoanPay
    // stops after the first installment. The 60 s interval keeps every installment small; the
    // payments are made well before the first due date.
    void
    testServiceFeeBeyondNumberDigits()
    {
        testcase("Service fee beyond a Number's digits");
        using namespace jtx;
        PrettyAsset const usd = issuer_["USD"];
        Number const serviceFee{10'000'000};
        Env env{*this, preFix()};
        LoanArgs const args{
            .issuerIsLender = true,
            .borrowerBalance = serviceFee * Number{100},
            .deposit = Number{10'989, -5},
            .principal = Number{693, -6},
            .serviceFee = serviceFee,
            .paymentTotal = 12,
            .scale = std::nullopt,
            .interestRate = TenthBips32{99'999},
            .managementFeeRate = TenthBips16{10'000},
            .paymentInterval = 60,
        };
        auto const keys = createLoan(env, args);
        if (!BEAST_EXPECT(env.le(keys.loan)))
            return;

        // Two, then three, then seven installments in one payment.
        std::uint32_t remaining = 12;
        for (std::uint32_t const installments : {2, 3, 7})
        {
            env(loan::pay(
                    borrower_,
                    keys.loan.key,
                    usd((serviceFee + Number{1}) * Number{installments}).value()),
                Fee(env.current()->fees().base * 40));
            env.close();
            remaining -= installments;
            BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == remaining);
        }
    }

    // The same fees on a late payment and a full payment, and on an overpayment, which the fix
    // no longer applies.
    void
    testOverpaymentLateAndFullFeesNeedSeventeenDigits()
    {
        using namespace jtx;
        PrettyAsset const usd = issuer_["USD"];
        LoanArgs const args{
            .borrowerBalance = Number{500'000'000'000LL},
            .deposit = Number{1'000},
            .principal = Number{1'000},
            .serviceFee = Number{100'000'000'000LL},
            .paymentTotal = 3,
            .scale = std::nullopt,
            .interestRate = TenthBips32{10'000},
            .managementFeeRate = TenthBips16{10'000},
            .loanFlags = tfLoanOverpayment,
            .latePaymentFee = Number{100'000'000'000LL},
            .lateInterestRate = TenthBips32{10'000},
            .closePaymentFee = Number{100'000'000'000LL},
        };
        {
            // The overpayment would take the payment past the size limit, so only the
            // installment is paid.
            testcase("Overpayment past the size limit is not applied");
            Env env{*this, preFix()};
            auto const keys = createLoan(env, args);
            enableFix(env);
            Number const periodicBefore = env.le(keys.loan)->at(sfPeriodicPayment);
            env(loan::pay(borrower_, keys.loan.key, usd(Number{100'000'000'500LL}).value()),
                Txflags(tfLoanOverpayment));
            env.close();
            // An overpayment would re-amortize the loan.
            BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == 2);
            BEAST_EXPECT(env.le(keys.loan)->at(sfPeriodicPayment) == periodicBefore);
        }
        {
            testcase("Late payment fees need 17 digits");
            Env env{*this, preFix()};
            auto const keys = createLoan(env, args);
            enableFix(env);
            env.close(std::chrono::seconds{3600 + 30});
            env(loan::pay(borrower_, keys.loan.key, usd(Number{200'000'001'000LL}).value()),
                Txflags(tfLoanLatePayment));
            env.close();
            BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == 2);
        }
        {
            testcase("Full payment fees need 17 digits");
            Env env{*this, preFix()};
            auto const keys = createLoan(env, args);
            enableFix(env);
            env(loan::pay(borrower_, keys.loan.key, usd(Number{200'000'000'000LL}).value()),
                Txflags(tfLoanFullPayment));
            env.close();
            BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == 0);
        }
    }

    // A full payment's total is the principal, the full payment interest and its management fee,
    // and the close payment fee. Each part is on the loan scale, but their sum needs 17 digits.
    void
    testFullPaymentFeesNeedSeventeenDigits()
    {
        using namespace jtx;
        PrettyAsset const usd = issuer_["USD"];
        struct Case
        {
            char const* name;
            FeatureBitset features;
            VaultVersion version;
        };
        std::vector<Case> const cases{
            {
                .name = "CashBasis",
                .features = withoutFixedPrecision(testableAmendments()),
                .version = VaultVersion::CashBasis,
            },
            // No FixedPrecision case: LoanSet refuses this close fee under fixLendingProtocolV1_2,
            // and a FixedPrecision vault without the fix (created under LendingProtocolV1_3) is not
            // run.
        };
        for (auto const& c : cases)
        {
            testcase << "Full payment fees need 17 digits: " << c.name;
            Env env{*this, c.features};
            LoanArgs const args{
                .borrowerBalance = Number{500'000'000'000LL},
                .deposit = Number{1'000},
                .principal = Number{1'000},
                .serviceFee = Number{0},
                .paymentTotal = 3,
                .scale = std::nullopt,
                .interestRate = TenthBips32{10'000},
                .managementFeeRate = TenthBips16{10'000},
                .closePaymentFee = Number{100'000'000'000LL},
            };
            auto const keys = createLoan(env, args);
            BEAST_EXPECT(getVaultVersion(env.le(keys.vault)) == c.version);
            // Ten minutes of interest is about 0.0019, far below one unit of the 1e11 fee.
            env.close(std::chrono::seconds{600});
            env(loan::pay(borrower_, keys.loan.key, usd(Number{100'000'002'000LL}).value()),
                Txflags(tfLoanFullPayment));
            env.close();
            BEAST_EXPECT(env.le(keys.loan)->at(sfPaymentRemaining) == 0);
        }
    }

public:
    void
    run() override
    {
        testIssuerFeeDebitsRoundAway();
        testRoundedTotalDebit();
        testFeeSumNeedsSeventeenDigits();
        testServiceAndManagementFeeNeedSeventeenDigits();
        testOverpaymentLateAndFullFeesNeedSeventeenDigits();
        testServiceFeeBeyondNumberDigits();
        testFullPaymentFeesNeedSeventeenDigits();
    }
};

BEAST_DEFINE_TESTSUITE(LoanPayRounding, tx, xrpl);

}  // namespace xrpl::test
