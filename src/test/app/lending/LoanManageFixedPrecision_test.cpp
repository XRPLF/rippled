#include <test/app/lending/LoanManageFixedPrecisionBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

// LoanManage-focused FixedPrecision tests: default and impair's effect on
// AssetsDeployed and LossUnrealized, First-Loss Capital cover on default, and
// the sole-holder clawback scenarios that need an impaired loan to produce
// their liquid/illiquid split.
class LoanManageFixedPrecision_test : public LoanManageFixedPrecisionBase
{
    void
    testLendingAssetsDeployedDefault()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: defaulting a Loan reduces AssetsDeployed by its outstanding principal");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        auto const fixture = setupLendingVault(env, owner, depositor, asset, Number{1'000});
        auto const loanKeylet = openLoan(env, fixture, Number{300}, 3);

        defaultAfterGrace(env, owner, loanKeylet);

        expectVault(env, fixture.vaultKeylet, {.assetsDeployed = Number{0}});
        checkVaultLoanSums(env, fixture, {loanKeylet}, "default");
    }

    // Default removes only the defaulted Loan's scheduled interest from
    // YieldUnrealized; another open Loan's interest stays.
    void
    testDefaultRemovesOnlyThatLoansScheduledInterest()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: default removes only the defaulted Loan's scheduled interest");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        auto const fixture = setupLendingVault(env, owner, depositor, asset, Number{1'000});
        auto const defaulted =
            openLoan(env, fixture, Number{300}, 3, {.interestRate = percentageToTenthBips(10)});
        auto const kept =
            openLoan(env, fixture, Number{200}, 3, {.interestRate = percentageToTenthBips(10)});

        auto const scheduledInterest = [&](Keylet const& k) {
            auto const loanSle = env.le(k);
            if (!BEAST_EXPECT(loanSle))
                return Number{0};
            return Number(loanSle->at(sfTotalValueOutstanding)) -
                Number(loanSle->at(sfPrincipalOutstanding)) -
                Number(loanSle->at(sfManagementFeeOutstanding));
        };
        auto const yield = [&] {
            auto const vaultSle = env.le(fixture.vaultKeylet);
            if (!BEAST_EXPECT(vaultSle))
                return Number{0};
            return Number(vaultSle->at(sfYieldUnrealized));
        };

        Number const defaultedInterest = scheduledInterest(defaulted);
        Number const keptInterest = scheduledInterest(kept);
        BEAST_EXPECT(defaultedInterest > beast::kZero);
        BEAST_EXPECT(keptInterest > beast::kZero);
        BEAST_EXPECT(yield() == defaultedInterest + keptInterest);

        defaultAfterGrace(env, owner, defaulted);

        BEAST_EXPECT(yield() == keptInterest);
        BEAST_EXPECT(scheduledInterest(kept) == keptInterest);
        expectVault(env, fixture.vaultKeylet, {.assetsDeployed = Number{200}});
        checkVaultLoanSums(env, fixture, {defaulted, kept}, "default with interest");
    }

    // A real LoanSet, LoanPay, default and LoanDelete. After each, the broker's DebtTotal is the
    // loan's PrincipalOutstanding, its OwnerCount counts the loan, and the vault's YieldUnrealized
    // is the loan's interest outstanding: what ValidLoanBroker and ValidVault check every step.
    void
    testBookkeepingFollowsTheLoan()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: DebtTotal, OwnerCount and YieldUnrealized follow the loan");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);
        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1'000},
            std::chrono::seconds{1'000'000},
            std::nullopt,
            TenthBips32(0),
            TenthBips32(0),
            TenthBips16(10'000));
        expectFixedPrecisionVault(env, fixture);

        auto const expectBooked =
            [&](Keylet const& loanKeylet, std::uint32_t ownerCount, std::string const& label) {
                auto const brokerSle = env.le(fixture.brokerKeylet);
                auto const vaultSle = env.le(fixture.vaultKeylet);
                auto const loanSle = env.le(loanKeylet);
                if (!BEAST_EXPECT(brokerSle && vaultSle))
                    return;
                Number const principal = loanSle ? Number(loanSle->at(sfPrincipalOutstanding)) : 0;
                Number const interest = loanSle
                    ? loanSle->at(sfTotalValueOutstanding) - loanSle->at(sfPrincipalOutstanding) -
                        loanSle->at(sfManagementFeeOutstanding)
                    : Number{};
                BEAST_EXPECTS(Number(brokerSle->at(sfDebtTotal)) == principal, label);
                BEAST_EXPECTS(brokerSle->at(sfOwnerCount) == ownerCount, label);
                BEAST_EXPECTS(Number(vaultSle->at(sfYieldUnrealized)) == interest, label);
            };

        auto const loanKeylet =
            openLoan(env, fixture, Number{300}, 3, {.interestRate = TenthBips32(12'000)});
        expectBooked(loanKeylet, 1, "after LoanSet");
        if (auto const loanSle = env.le(loanKeylet); BEAST_EXPECT(loanSle))
        {
            BEAST_EXPECT(
                loanSle->at(sfTotalValueOutstanding) > loanSle->at(sfPrincipalOutstanding));
        }

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        env(pay(depositor, loanKeylet.key, asset(Number(loanSle->at(sfPeriodicPayment))).value()));
        env.close();
        expectBooked(loanKeylet, 1, "after LoanPay");
        if (auto const paidSle = env.le(loanKeylet); BEAST_EXPECT(paidSle))
            BEAST_EXPECT(paidSle->at(sfPaymentRemaining) == 2);

        defaultAfterGrace(env, owner, loanKeylet);
        expectBooked(loanKeylet, 1, "after default");
        if (auto const defaultedSle = env.le(loanKeylet); BEAST_EXPECT(defaultedSle))
            BEAST_EXPECT(defaultedSle->isFlag(lsfLoanDefault));

        env(del(owner, loanKeylet.key));
        env.close();
        BEAST_EXPECT(!env.le(loanKeylet));
        expectBooked(loanKeylet, 0, "after LoanDelete");
    }

    void
    testLendingDefaultWithPartialCover()
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        testcase("Lending: default with partial First-Loss Capital cover");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env, {.ownerFunds = 40});

        // 10% minimum cover on 300 of debt needs a deposit of 30; 50% liquidation
        // moves only 15 on default, leaving CoverAvailable at 15.
        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1'000},
            std::chrono::seconds{1'000'000},
            std::nullopt,
            percentageToTenthBips(10),
            percentageToTenthBips(50));

        env(coverDeposit(owner, fixture.brokerKeylet.key, asset(30).value()));
        env.close();

        auto const loanKeylet = openLoan(env, fixture, Number{300}, 3);

        auto const brokerSleBefore = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSleBefore))
            return;
        Number const coverBefore = brokerSleBefore->at(sfCoverAvailable);
        BEAST_EXPECT(coverBefore == Number{30});

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        closePastGrace(env, loanKeylet);

        auto const before = snapshotVault(env, fixture.vaultKeylet, asset);
        Number const principalBefore = loanSle->at(sfPrincipalOutstanding);
        BEAST_EXPECT(before.assetsDeployed == principalBefore);
        checkVaultLoanSums(env, fixture, {loanKeylet}, "partial cover default, before default");

        env(manage(owner, loanKeylet.key, tfLoanDefault));
        env.close();

        auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
        auto const brokerSleAfter = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSleAfter))
            return;

        Number const coverAfter = brokerSleAfter->at(sfCoverAvailable);
        Number const coverMoved = coverBefore - coverAfter;
        BEAST_EXPECT(coverMoved == Number{15});
        BEAST_EXPECT(coverAfter == Number{15});

        // AssetsDeployed drops by the full principal, not just the covered part.
        BEAST_EXPECT(before.assetsDeployed - after.assetsDeployed == principalBefore);
        BEAST_EXPECT(after.assetsDeployed == beast::kZero);
        BEAST_EXPECT(after.available - before.available == coverMoved);
        BEAST_EXPECT(before.total - after.total == principalBefore - coverMoved);
        expectVault(env, fixture.vaultKeylet, {});
        checkVaultLoanSums(env, fixture, {loanKeylet}, "partial cover default, after default");
    }

    void
    testLendingDefaultOfImpairedLoan()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: defaulting an impaired Loan reverses LossUnrealized and drops "
            "AssetsDeployed");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        auto const fixture = setupLendingVault(env, owner, depositor, asset, Number{1'000});
        auto const loanKeylet = openLoan(env, fixture, Number{300}, 3);

        // Impair once late, before the grace period ends.
        impairWhenLate(env, owner, loanKeylet);

        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        Number const lossUnrealizedAtImpair = vaultSle->at(sfLossUnrealized);
        BEAST_EXPECT(lossUnrealizedAtImpair == Number{300});
        Number const assetsDeployedBeforeDefault = vaultSle->at(sfAssetsDeployed);
        BEAST_EXPECT(assetsDeployedBeforeDefault == Number{300});
        checkVaultLoanSums(env, fixture, {loanKeylet}, "default of impaired loan, after impair");

        defaultAfterGrace(env, owner, loanKeylet);

        auto const vaultSleAfter = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSleAfter))
            return;

        // The realized loss cancels the paper loss booked at impair time.
        BEAST_EXPECT(vaultSleAfter->at(sfLossUnrealized) == beast::kZero);
        BEAST_EXPECT(vaultSleAfter->at(sfAssetsDeployed) == beast::kZero);
        BEAST_EXPECT(
            assetsDeployedBeforeDefault - vaultSleAfter->at(sfAssetsDeployed) == Number{300});
        BEAST_EXPECT(vaultSleAfter->at(sfAssetsTotal) == getAssetsTotal(vaultSleAfter));
        checkVaultLoanSums(env, fixture, {loanKeylet}, "default of impaired loan, after default");
    }

    // Impair, unimpair, impair again, then default, checking
    // checkVaultLoanSums after every step. Runs on any asset.
    //
    // The broker can not unimpair a late loan, so the borrower pays the late instalment, which
    // brings the loan up to date and unimpairs it.
    void
    checkImpairUnimpairDefault(
        test::jtx::Env& env,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        PrettyAsset const& asset,
        Number const& depositAmount,
        Number const& principal,
        std::string const& label)
    {
        using namespace test::jtx;
        using namespace loan;

        // The loan bears no interest, so every instalment is an equal share of the principal.
        std::uint32_t const paymentTotal = 3;
        Number const instalment = principal / paymentTotal;

        auto const fixture = setupLendingVault(env, owner, depositor, asset, depositAmount);
        // Only a FixedPrecision vault tracks AssetsDeployed.
        expectFixedPrecisionVault(env, fixture);
        auto const loanKeylet = openLoan(env, fixture, principal, paymentTotal);

        auto const expectLossAndAssetsDeployed = [&](Number const& loss,
                                                     Number const& assetsDeployed) {
            auto const vaultSle = env.le(fixture.vaultKeylet);
            if (!BEAST_EXPECT(vaultSle))
                return;
            BEAST_EXPECT(Number(vaultSle->at(sfLossUnrealized)) == loss);
            BEAST_EXPECT(Number(vaultSle->at(sfAssetsDeployed)) == assetsDeployed);
        };

        impairWhenLate(env, owner, loanKeylet);
        expectLossAndAssetsDeployed(principal, principal);
        checkVaultLoanSums(env, fixture, {loanKeylet}, label + " after impair");

        // Unimpair reverses the paper loss; AssetsDeployed drops by the principal repaid.
        env(pay(depositor, loanKeylet.key, STAmount{asset.raw(), instalment}, tfLoanLatePayment));
        env.close();
        expectLossAndAssetsDeployed(0, principal - instalment);
        checkVaultLoanSums(env, fixture, {loanKeylet}, label + " after unimpair");

        impairWhenLate(env, owner, loanKeylet);
        checkVaultLoanSums(env, fixture, {loanKeylet}, label + " after second impair");

        defaultAfterGrace(env, owner, loanKeylet);
        expectLossAndAssetsDeployed(0, 0);
        checkVaultLoanSums(env, fixture, {loanKeylet}, label + " after default");
    }

    void
    testLendingImpairUnimpairDefault()
    {
        using namespace test::jtx;

        {
            testcase("Lending: FP XRP vault -- impair, unimpair, impair, default");

            Account const owner{"owner"};
            Account const depositor{"depositor"};
            PrettyAsset const asset = xrpIssue();

            Env env(*this, features());
            env.fund(XRP(1'000'000), owner, depositor);
            env.close();

            checkImpairUnimpairDefault(
                env, owner, depositor, asset, Number{1'000}, Number{300}, "XRP");
        }

        {
            testcase("Lending: FP MPT vault -- impair, unimpair, impair, default");

            Env env(*this, features());
            auto const [issuer, owner, depositor, asset] =
                setupMpt(env, {.maxAmt = 100'000, .withDepositor = true, .holderFunds = 1'000});

            checkImpairUnimpairDefault(
                env, owner, depositor, asset, Number{1'000}, Number{300}, "MPT");
        }
    }

    // With fixLendingProtocolV1_2 the broker can not unimpair a loan while a payment is overdue.
    // The loan stays impaired and the vault keeps its paper loss of the 300 lent.
    void
    testUnimpairLateLoanRejected(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: a late loan can not be unimpaired, " + getAssetKindName(kind));

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupAssetAccounts(env, kind);
        auto const fixture = setupLendingVault(env, owner, depositor, asset, Number{1'000});
        auto const loanKeylet = openLoan(env, fixture, Number{300}, 3);
        impairWhenLate(env, owner, loanKeylet);

        env(manage(owner, loanKeylet.key, tfLoanUnimpair), Ter(tecNO_PERMISSION));
        env.close();

        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanSle && vaultSle))
            return;
        BEAST_EXPECT(getVaultVersion(vaultSle) == VaultVersion::FixedPrecision);
        BEAST_EXPECT(loanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(Number(vaultSle->at(sfLossUnrealized)) == Number{300});
        BEAST_EXPECT(Number(vaultSle->at(sfAssetsDeployed)) == Number{300});
        checkVaultLoanSums(env, fixture, {loanKeylet});
    }

    // Without fixLendingProtocolV1_2 the broker can still unimpair a late loan, which clears the
    // paper loss and leaves the due date alone. The vault is created with the amendment on, which
    // makes it FixedPrecision, and the amendment is switched off before the broker unimpairs the
    // loan.
    void
    testUnimpairLateLoanWithoutFix(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a late loan can be unimpaired without fixLendingProtocolV1_2, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupAssetAccounts(env, kind);
        auto const fixture = setupLendingVault(env, owner, depositor, asset, Number{1'000});
        auto const loanKeylet = openLoan(env, fixture, Number{300}, 3);
        impairWhenLate(env, owner, loanKeylet);
        env.disableFeature(fixLendingProtocolV1_2);
        env.close();
        std::uint32_t const dueDateBefore = env.le(loanKeylet)->at(sfNextPaymentDueDate);

        env(manage(owner, loanKeylet.key, tfLoanUnimpair));
        env.close();

        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanSle && vaultSle))
            return;
        BEAST_EXPECT(getVaultVersion(vaultSle) == VaultVersion::FixedPrecision);
        BEAST_EXPECT(!loanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(loanSle->at(sfNextPaymentDueDate) == dueDateBefore);
        BEAST_EXPECT(vaultSle->at(sfLossUnrealized) == beast::kZero);
        checkVaultLoanSums(env, fixture, {loanKeylet});
    }

    void
    testCoarsenedVaultDefaultWithPartialCover()
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        testcase("Lending: default with partial First-Loss Capital cover on a coarsened vault");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(
            env,
            {
                .depositorTrust = 30'000'000,
                .ownerTrust = 1'000'000,
                .depositorFunds = 10'000'000,
                .ownerFunds = 200'000,
            });

        // Minimum cover is checked at every origination against the broker's
        // cumulative DebtTotal, so it must cover the 700,000 coarsening loan too.
        // 150,000 covers 10% of the largest cumulative DebtTotal (750,000).
        Number const defaultLoanPrincipal{50'000};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = defaultLoanPrincipal,
                            .paymentInterval = 1000 * 24 * 60 * 60,
                        },
                    },
                .coverRateMinimum = percentageToTenthBips(10),
                .coverRateLiquidation = percentageToTenthBips(50),
                .coverDeposit = Number{150'000},
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& brokerKeylet = coarsened.fixture.brokerKeylet;
        auto const& loanKeylet = coarsened.loanKeylets[1];
        expectCoarsened(env, coarsened);

        auto const brokerSleBefore = env.le(brokerKeylet);
        auto const loanSleBefore = env.le(loanKeylet);
        if (!BEAST_EXPECT(brokerSleBefore) || !BEAST_EXPECT(loanSleBefore))
            return;
        Number const coverBefore = brokerSleBefore->at(sfCoverAvailable);
        BEAST_EXPECT(coverBefore == Number{150'000});
        Number const principalBefore = loanSleBefore->at(sfPrincipalOutstanding);
        BEAST_EXPECT(principalBefore == defaultLoanPrincipal);

        closePastGrace(env, loanKeylet);
        auto const before = snapshotVault(env, vaultKeylet, asset);

        env(manage(owner, loanKeylet.key, tfLoanDefault));
        env.close();

        auto const after = snapshotVault(env, vaultKeylet, asset);
        auto const brokerSleAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSleAfter))
            return;

        Number const coverMoved = coverBefore - Number(brokerSleAfter->at(sfCoverAvailable));
        // coverMoved is 50% of 10% of the broker's cumulative DebtTotal at default,
        // capped at this loan's principal and CoverAvailable. The exact value
        // depends on how much the coarsening loan had repaid.
        BEAST_EXPECT(coverMoved > beast::kZero);
        BEAST_EXPECT(coverMoved < defaultLoanPrincipal);
        BEAST_EXPECT(coverMoved <= coverBefore);
        // The rate amount is DebtTotal * 10% * 50%. It is rounded on the broker
        // grid and then floored on AssetsAvailable's grid, so the cover moved is
        // at most the rate amount and less than one live unit below it.
        {
            auto const vaultSle = env.le(vaultKeylet);
            if (!BEAST_EXPECT(vaultSle))
                return;
            Number const rateAmount = Number(brokerSleBefore->at(sfDebtTotal)) * Number{5, -2};
            Number const liveUnit{1, getVaultScale(vaultSle)};
            BEAST_EXPECT(coverMoved <= rateAmount);
            BEAST_EXPECT(rateAmount - coverMoved < liveUnit);
        }
        // The broker pseudo-account's balance moves by exactly the cover moved.
        {
            Account const brokerPseudo{"brokerPseudo", brokerSleAfter->at(sfAccount)};
            BEAST_EXPECT(
                Number(env.balance(brokerPseudo, asset).value()) ==
                Number(brokerSleAfter->at(sfCoverAvailable)));
        }

        // AssetsDeployed drops by the full principal; AssetsAvailable rises by the cover
        // moved.
        BEAST_EXPECT(before.assetsDeployed - after.assetsDeployed == principalBefore);
        BEAST_EXPECT(after.available - before.available == coverMoved);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultDefaultWithPartialCover");
    }

    void
    testCoarsenedVaultMultipleDefaultsAndImpair()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: repeated zero-cover defaults and an impair on a coarsened vault, then "
            "final withdrawal stays refused");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        // defaultA and defaultB are off-grid (a nonzero digit below the coarsened
        // live unit) to check AssetsDeployed stays exact through default.
        Number const defaultAPrincipal{40'0000000003LL, -10};
        Number const defaultBPrincipal{35'0000000007LL, -10};
        Number const remainingPrincipal{30'000};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .loanPrincipal = Number{300'000},
                .extraLoans =
                    {
                        ExtraLoan{.principal = defaultAPrincipal},
                        ExtraLoan{.principal = defaultBPrincipal},
                        ExtraLoan{.principal = remainingPrincipal},
                    },
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& coarseningLoanKeylet = coarsened.loanKeylets[0];
        auto const& defaultALoanKeylet = coarsened.loanKeylets[1];
        auto const& defaultBLoanKeylet = coarsened.loanKeylets[2];
        auto const& remainingLoanKeylet = coarsened.loanKeylets[3];

        auto const vaultSle0 = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        BEAST_EXPECT(getVaultScale(vaultSle0) > getVaultBaseScale(vaultSle0));
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (after coarsening)");

        // defaultA: impaired, then defaulted. Both defaults are zero-cover
        // (coverRateMinimum is 0).
        env(manage(owner, defaultALoanKeylet.key, tfLoanImpair));
        env.close();
        env(manage(owner, defaultALoanKeylet.key, tfLoanDefault));
        env.close();
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (after defaultA)");

        env(manage(owner, defaultBLoanKeylet.key, tfLoanDefault));
        env.close();
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (after defaultB)");

        // Once its next payment is past its grace period, the coarsening loan can be defaulted
        // too.
        closePastGracePeriod(env, coarseningLoanKeylet);
        env(manage(owner, coarseningLoanKeylet.key, tfLoanDefault));
        env.close();
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (after third default)");

        auto const vaultSleAfterDefaults = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleAfterDefaults))
            return;
        BEAST_EXPECT(
            Number(vaultSleAfterDefaults->at(sfAssetsDeployed)) == Number(remainingPrincipal));

        env(manage(owner, remainingLoanKeylet.key, tfLoanImpair));
        env.close();
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (after impair)");

        auto const vaultSleImpaired = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleImpaired))
            return;
        BEAST_EXPECT(Number(vaultSleImpaired->at(sfAssetsDeployed)) != beast::kZero);

        // Withdrawals need the Redemption phase.
        env.close(coarsened.fixture.redemptionDate + std::chrono::seconds{1});

        // A withdrawal of the full share value is a final withdrawal; AssetsDeployed != 0
        // makes it report tecHAS_OBLIGATIONS.
        Number const assetsTotal = getAssetsTotal(vaultSleImpaired);
        env(coarsened.fixture.vault.withdraw(
                {.depositor = depositor, .id = vaultKeylet.key, .amount = asset(assetsTotal)}),
            Ter(tecHAS_OBLIGATIONS));
        env.close();

        auto const vaultSleFinal = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleFinal))
            return;
        BEAST_EXPECT(Number(vaultSleFinal->at(sfAssetsDeployed)) != beast::kZero);
        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultMultipleDefaultsAndImpair (final)");
    }

    struct SmallAssetsDeployedState
    {
        CoarsenedVault coarsened;
        Number assetsDeployed;
        Number available;
    };

    // Reaches the small-AssetsDeployed state: a second loan is overpaid down to a
    // sub-live-unit remainder dust (one base unit at Scale 10, under the 5e-10
    // half live unit), then the coarsening loan is defaulted, leaving dust as the
    // only AssetsDeployed. Asserts the rounding hazard: AssetsAvailable + AssetsDeployed,
    // rounded to 16 digits, equals AssetsAvailable.
    SmallAssetsDeployedState
    setupSmallAssetsDeployedVault(
        test::jtx::Env& env,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        PrettyAsset const& asset,
        std::string const& label)
    {
        using namespace test::jtx;
        using namespace loan;

        Number const overpayPrincipal{1'000};
        Number const dust{1, -10};
        auto coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = overpayPrincipal,
                            .flags = tfLoanOverpayment,
                            .paymentTotal = 2,
                            .paymentInterval = 1000 * 24 * 60 * 60,
                        },
                    },
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& coarseningLoanKeylet = coarsened.loanKeylets[0];
        auto const& dustLoanKeylet = coarsened.loanKeylets[1];
        expectCoarsened(env, coarsened);

        env(
            pay(depositor,
                dustLoanKeylet.key,
                asset(overpayPrincipal - dust).value(),
                tfLoanOverpayment));
        env.close();

        auto const dustLoanSle = env.le(dustLoanKeylet);
        if (BEAST_EXPECT(dustLoanSle))
        {
            BEAST_EXPECT(Number(dustLoanSle->at(sfPrincipalOutstanding)) == dust);
            BEAST_EXPECT(dustLoanSle->at(sfPaymentRemaining) == 1);
        }
        checkVaultLoanSums(env, coarsened, label + " (after overpay)");

        closePastGracePeriod(env, coarseningLoanKeylet);
        env(manage(owner, coarseningLoanKeylet.key, tfLoanDefault));
        env.close();
        checkVaultLoanSums(env, coarsened, label + " (after default)");

        auto const vaultSle = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
        {
            return {
                .coarsened = std::move(coarsened),
                .assetsDeployed = Number{0},
                .available = Number{0},
            };
        }
        Number const assetsDeployed = vaultSle->at(sfAssetsDeployed);
        Number const available = vaultSle->at(sfAssetsAvailable);
        BEAST_EXPECT(assetsDeployed == dust);
        BEAST_EXPECT(assetsDeployed != beast::kZero);
        BEAST_EXPECT(getVaultScale(vaultSle) != getVaultBaseScale(vaultSle));

        STAmount const roundedTotal = STAmount{asset.raw(), available + assetsDeployed};
        STAmount const availableAmount = STAmount{asset.raw(), available};
        BEAST_EXPECT(roundedTotal == availableAmount);

        return {
            .coarsened = std::move(coarsened),
            .assetsDeployed = assetsDeployed,
            .available = available,
        };
    }

    // The tecHAS_OBLIGATIONS guard in VaultWithdraw exists for this case: with
    // AssetsDeployed under half a live unit, AssetsAvailable + AssetsDeployed rounds to
    // AssetsAvailable, so the insufficient-funds check would pass and the vault
    // would end with no shares or assets but non-zero AssetsDeployed.
    void
    testCoarsenedVaultSmallAssetsDeployedFinalWithdrawalRejected()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: full-value VaultWithdraw stays refused on a coarsened vault even when "
            "AssetsDeployed is smaller than half the live unit");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        auto const state = setupSmallAssetsDeployedVault(
            env,
            owner,
            depositor,
            asset,
            "testCoarsenedVaultSmallAssetsDeployedFinalWithdrawalRejected");
        auto const& coarsened = state.coarsened;
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;

        env.close(coarsened.fixture.redemptionDate + std::chrono::seconds{1});

        // Name the full share count, not an asset amount: an asset amount equal to
        // AssetsAvailable truncates the derived share count below the full supply and
        // would miss isFinalWithdrawal, masking the guard under test.
        auto const vaultSle = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        auto const shareMPTID = vaultSle->at(sfShareMPTID);
        auto const issuanceBefore = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(issuanceBefore))
            return;
        STAmount const allShares{
            MPTIssue{shareMPTID}, Number(issuanceBefore->getFieldU64(sfOutstandingAmount))};

        env(coarsened.fixture.vault.withdraw(
                {.depositor = depositor, .id = vaultKeylet.key, .amount = allShares}),
            Ter(tecHAS_OBLIGATIONS));
        env.close();

        auto const after = snapshotVault(env, vaultKeylet, asset);
        BEAST_EXPECT(after.assetsDeployed == state.assetsDeployed);
        BEAST_EXPECT(after.available == state.available);
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultSmallAssetsDeployedFinalWithdrawalRejected (final)");
    }

    // Clawback counterpart of testCoarsenedVaultSmallAssetsDeployedFinalWithdrawalRejected:
    // a full clawback hits the same rounding hazard, and the tecHAS_OBLIGATIONS
    // guard fires.
    void
    testCoarsenedVaultSmallAssetsDeployedFullClawbackRejected()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: full-value VaultClawback stays refused on a coarsened vault even when "
            "AssetsDeployed is smaller than half the live unit");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env, true);

        auto const state = setupSmallAssetsDeployedVault(
            env,
            owner,
            depositor,
            asset,
            "testCoarsenedVaultSmallAssetsDeployedFullClawbackRejected");
        auto const& coarsened = state.coarsened;
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;

        env(coarsened.fixture.vault.clawback(
                {.issuer = issuer, .id = vaultKeylet.key, .holder = depositor}),
            Ter(tecHAS_OBLIGATIONS));
        env.close();

        auto const after = snapshotVault(env, vaultKeylet, asset);
        BEAST_EXPECT(after.assetsDeployed == state.assetsDeployed);
        BEAST_EXPECT(after.available == state.available);
        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultSmallAssetsDeployedFullClawbackRejected (final)");
    }

    void
    testCoarsenedVaultDefaultCoverCrossesPowerOfTenUpward()
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        testcase(
            "Lending: a default's cover credit that crosses a power of ten keeps "
            "AssetsAvailable at 16 digits");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(
            env,
            {
                .depositorTrust = 30'000'000,
                .ownerTrust = 1'000'000,
                .depositorFunds = 10'000'000,
                .ownerFunds = 200'000,
            });

        // Replays testCoarsenedVaultDefaultWithPartialCover's setup. The loan must
        // be an ExtraLoan: LoanSet's Open-zone guard refuses origination on a
        // coarsened vault.
        Number const defaultLoanPrincipal{50'000};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = defaultLoanPrincipal,
                            .paymentInterval = 1000 * 24 * 60 * 60,
                        },
                    },
                .coverRateMinimum = percentageToTenthBips(10),
                .coverRateLiquidation = percentageToTenthBips(50),
                .coverDeposit = Number{150'000},
            });
        // Default overdueDays (800) coarsens AssetsAvailable's own grid, not just
        // getVaultScale(); the crossing below must exercise the 17th-digit sum
        // floor in creditToPosteriorAvailableScale, not just a 15-to-16-digit
        // widening that every rounding mode handles identically.
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& defaultLoanKeylet = coarsened.loanKeylets[1];
        expectCoarsened(env, coarsened);

        auto const loanSleBefore = env.le(defaultLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        Number const principalBefore = loanSleBefore->at(sfPrincipalOutstanding);
        closePastGrace(env, defaultLoanKeylet);

        auto const brokerSle0 = env.le(coarsened.fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSle0))
            return;
        Number const cumulativeDebtTotal = brokerSle0->at(sfDebtTotal);
        Number const coverAvailableBefore = brokerSle0->at(sfCoverAvailable);

        // Mirror LoanManage::defaultLoanFixedPrecision's rawCover formula so the
        // test can independently predict the credited amount and place
        // AssetsAvailable right below the power-of-ten crossing.
        Number const rawCoverUncapped = [&] {
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            Number const minimumCover =
                tenthBipsOfValue(cumulativeDebtTotal, percentageToTenthBips(10));
            return std::min(
                tenthBipsOfValue(minimumCover, percentageToTenthBips(50)), principalBefore);
        }();
        Number const rawCoverCapped = std::min(rawCoverUncapped, coverAvailableBefore);

        // rawCoverCapped is the exact pre-grid-rounding cover amount, so the
        // shrink target can place AssetsAvailable right at the crossing instead
        // of guessing with a conservative estimate.
        Number const margin{1'000};
        Number const powerOfTen{100'000};
        Number const shrinkTarget = powerOfTen - rawCoverCapped + margin;
        BEAST_EXPECT(shrinkTarget > beast::kZero);
        BEAST_EXPECT(shrinkTarget < powerOfTen);

        // Withdrawals need the Redemption phase.
        env.close(coarsened.fixture.redemptionDate + std::chrono::seconds{1});

        // Bring AssetsAvailable close to (but above) the boundary in one withdrawal.
        Number const step = snapshotVault(env, vaultKeylet, asset).available - shrinkTarget;
        if (step > beast::kZero)
        {
            env(coarsened.fixture.vault.withdraw(
                {.depositor = depositor, .id = vaultKeylet.key, .amount = asset(step)}));
            env.close();
        }

        auto const before = snapshotVault(env, vaultKeylet, asset);
        BEAST_EXPECT(before.available < powerOfTen);

        // Independently predict the credited cover with two-stage grid
        // rounding: round at the broker's posterior cover grid, then floor the
        // sum at AssetsAvailable's own posterior grid. Production rounds the
        // sum up when CoverAvailable can pay for it and floors otherwise; here
        // the cover is already on the grid, so the round-up adds nothing and
        // both agree with this floored prediction.
        auto const vaultSleBeforeDefault = env.le(vaultKeylet);
        auto const brokerSleBeforeDefault = env.le(coarsened.fixture.brokerKeylet);
        if (!BEAST_EXPECT(vaultSleBeforeDefault) || !BEAST_EXPECT(brokerSleBeforeDefault))
            return;
        STAmount const brokerRoundedCover = [&] {
            NumberRoundModeGuard const mg(Number::RoundingMode::TowardsZero);
            return debitToPosteriorBrokerCoverScale(
                vaultSleBeforeDefault,
                brokerSleBeforeDefault,
                STAmount{asset, rawCoverCapped},
                Number::RoundingMode::TowardsZero);
        }();
        STAmount const expectedCoverAmount = creditToPosteriorAvailableScale(
            vaultSleBeforeDefault, brokerRoundedCover, Number::RoundingMode::Downward);
        // rawCoverCapped is itself an exact multiple of the grid for these
        // numbers, so the two-stage rounding is not guaranteed to discard a
        // digit here; the point of this test is that the production code and
        // this independent prediction agree exactly, and that the result
        // lands on the posterior grid across the power-of-ten crossing.
        BEAST_EXPECT(Number(expectedCoverAmount) <= rawCoverCapped);

        env(manage(owner, defaultLoanKeylet.key, tfLoanDefault));
        env.close();

        auto const after = snapshotVault(env, vaultKeylet, asset);
        Number const coverMoved = after.available - before.available;

        // AssetsDeployed drops by the full principal; the cover credited back is
        // the on-grid amount computed above (round-up adds nothing to an
        // on-grid cover), not the raw rate-based figure, and is large enough
        // to cross powerOfTen upward.
        BEAST_EXPECT(before.assetsDeployed - after.assetsDeployed == principalBefore);
        BEAST_EXPECT(coverMoved == Number(expectedCoverAmount));
        BEAST_EXPECT(coverMoved <= rawCoverCapped);
        BEAST_EXPECT(expectAvailableAtSixteenDigits(env, vaultKeylet, asset) >= powerOfTen);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultDefaultCoverCrossesPowerOfTenUpward");
    }

    // A default whose cover needs finer digits than CoverAvailable's posterior
    // grid. The Vault side stays exact and CoverAvailable rounds to nearest,
    // the same way the broker pseudo-account's trust line does, so the
    // LoanBroker invariant (CoverAvailable equals the pseudo-account balance)
    // holds.
    //
    // CoverAvailable passes the Open limit only through LoanPay's fee redirect,
    // which has no Open-limit check: the owner's trust line is deep frozen, so
    // a large service fee lands in cover and coarsens its grid to 1e-5 while
    // AssetsAvailable stays on the 1e-6 base grid.
    void
    testDefaultCoverRoundsOnCoarsenedBrokerGrid()
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        testcase("Lending: default cover rounds on a coarsened CoverAvailable grid");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(
            env,
            {
                .depositorTrust = 100'000'000'000,
                .ownerTrust = 1'000'000,
                .depositorFunds = 30'000'000'000,
                .ownerFunds = 10'000,
            });

        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1'000'000},
            std::chrono::seconds{1'000'000},
            std::uint8_t{6},
            percentageToTenthBips(10),
            percentageToTenthBips(50));
        env(coverDeposit(owner, fixture.brokerKeylet.key, asset(1'000)));
        env.close();

        // Loan A carries a service fee on each of its 3 installments, each under the 1e10 limit.
        // Together they carry CoverAvailable past 1e10. Loan B is the one defaulted. B's principal
        // has a 1e-6 digit, so its cover does too.
        Number const serviceFee{4'000'000'000};
        auto const brokerSle0 = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSle0))
            return;
        auto const loanAKeylet = keylet::loan(
            fixture.brokerKeylet.key, SeqProxy::rawSequence(brokerSle0->at(sfLoanSequence)));
        env(set(depositor, fixture.brokerKeylet.key, Number{1'000}),
            kLoanServiceFee(serviceFee),
            kGracePeriod(60),
            kPaymentInterval(120),
            kPaymentTotal(3),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        Number const principalB{1234567801, -6};
        auto const loanBKeylet = openLoan(env, fixture, principalB, 1);

        // Deep freeze the owner so the service fee is redirected into cover.
        env(trust(issuer, owner["USD"](0), tfSetFreeze | tfSetDeepFreeze));
        env.close();

        auto const loanASle = env.le(loanAKeylet);
        if (!BEAST_EXPECT(loanASle))
            return;
        // One installment per payment, with a unit to spare for the larger last installment.
        Number const paymentA = Number(loanASle->at(sfPeriodicPayment)) + Number{1} + serviceFee;
        for (int i = 0; i < 3; ++i)
        {
            env(pay(depositor, loanAKeylet.key, asset(paymentA).value()));
            env.close();
        }

        auto const brokerSleBefore = env.le(fixture.brokerKeylet);
        auto const vaultSleBefore = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(brokerSleBefore) || !BEAST_EXPECT(vaultSleBefore))
            return;
        Number const coverBefore = brokerSleBefore->at(sfCoverAvailable);
        // CoverAvailable is past 1e10, so its grid is 1e-5; AssetsAvailable
        // is still on the 1e-6 base grid.
        BEAST_EXPECT(coverBefore > Number(1, 10));
        BEAST_EXPECT(Number(vaultSleBefore->at(sfAssetsAvailable)) < Number(1, 10));

        closePastGrace(env, loanBKeylet);
        auto const before = snapshotVault(env, fixture.vaultKeylet, asset);

        env(manage(owner, loanBKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
        auto const brokerSleAfter = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSleAfter))
            return;
        Number const coverAfter = brokerSleAfter->at(sfCoverAvailable);

        // DebtTotal is principalB alone (loan A is paid off): cover is
        // 5% of 1234.567801 = 61.72839005, rounded up on the 1e-6 grid. A principal whose cover
        // ends in 5 at 1e-6 would make CoverAvailable - cover a tie on the 1e-5 grid.
        Number const expectedCover{61728391, -6};
        BEAST_EXPECT(after.available - before.available == expectedCover);
        // CoverAvailable - cover needs a 1e-6 digit its 1e-5 grid cannot hold,
        // so the broker absorbs the rounding.
        BEAST_EXPECT(coverBefore - coverAfter != expectedCover);
        BEAST_EXPECT(abs((coverBefore - coverAfter) - expectedCover) <= Number(5, -6));
        BEAST_EXPECT(coverAfter == Number(STAmount{asset, coverBefore - expectedCover}));
        // The broker pseudo-account's trust line rounds the same way.
        Account const brokerPseudo{"brokerPseudo", brokerSleAfter->at(sfAccount)};
        BEAST_EXPECT(Number(env.balance(brokerPseudo, asset).value()) == coverAfter);

        checkVaultLoanSums(
            env, fixture, {loanBKeylet}, "testDefaultCoverRoundsOnCoarsenedBrokerGrid");
    }

    // Default cover on a coarsened IOU vault at Scale 1 (base unit 0.1). Loan A, which the income
    // broker lends, is paid 800 days late and takes AssetsAvailable past 10^15, so the vault
    // coarsens. A second broker lends loan B and holds its First-Loss Capital. Loan C lets the
    // test move AssetsAvailable to an exact value.
    struct DefaultCoverVault
    {
        LendingFixture fixture;
        Keylet coverBroker;
        Keylet loanA;
        Keylet loanB;
        Keylet loanC;
    };

    struct DefaultOutcome
    {
        Number coverPaid{0};
        Number vaultCredit{0};
        Number availableAfter{0};
        // AssetsAvailable + AssetsDeployed before and after.
        Number exactTotalBefore{0};
        Number exactTotalAfter{0};
        Number coverAvailableAfter{0};
    };

    static constexpr std::uint32_t kDefaultCoverGrace = 60;
    static constexpr std::uint32_t kLoanCInstallments = 20;

    // 999,999,999,999,999.9: the last base unit below 10^15.
    static Number
    defaultCoverTarget()
    {
        return Number{9'999'999'999'999'999LL, -1};
    }

    static AssetAccounts
    setupDefaultCoverIou(test::jtx::Env& env)
    {
        return setupIou(
            env,
            {
                .depositorTrust = Number{30'000'000'000'000'000LL},
                .depositorFunds = Number{10'000'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
    }

    static void
    createZeroInterestLoan(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        Keylet const& broker,
        Number const& principal,
        std::uint32_t paymentTotal,
        std::uint32_t paymentInterval,
        TenthBips32 lateInterestRate,
        std::uint32_t flags = 0)
    {
        using namespace test::jtx;
        using namespace loan;

        env(set(fixture.depositor, broker.key, principal, flags),
            kInterestRate(TenthBips32(0)),
            kLateInterestRate(lateInterestRate),
            kGracePeriod(kDefaultCoverGrace),
            kPaymentInterval(paymentInterval),
            kPaymentTotal(paymentTotal),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
    }

    // The cover broker's CoverRateLiquidation is 100%, so the cover is the loan's principal scaled
    // by coverRateMinimum.
    DefaultCoverVault
    setupDefaultCoverVault(
        test::jtx::Env& env,
        AssetAccounts const& accounts,
        TenthBips32 coverRateMinimum,
        Number const& coverDeposit,
        Number const& principalB,
        std::uint32_t paymentTotalB)
    {
        using namespace test::jtx;
        using namespace std::chrono_literals;

        auto const& asset = accounts.asset;
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            asset,
            Number{899'999'000'000'000LL},
            15 * 365 * 24h,
            std::uint8_t{1});

        auto const coverBroker =
            keylet::loanBroker(accounts.owner.id(), SeqProxy::rawSequence(env.seq(accounts.owner)));
        env(loan_broker::set(accounts.owner, fixture.vaultKeylet.key),
            loan_broker::kCoverRateMinimum(coverRateMinimum),
            loan_broker::kCoverRateLiquidation(percentageToTenthBips(100)));
        env.close();
        env(loan_broker::coverDeposit(
            accounts.owner, coverBroker.key, asset(coverDeposit).value()));
        env.close();

        // Each broker numbers its loans from 1.
        Keylet const loanA = keylet::loan(fixture.brokerKeylet.key, SeqProxy::rawSequence(1));
        DefaultCoverVault setup{
            .fixture = fixture,
            .coverBroker = coverBroker,
            .loanA = loanA,
            .loanB = keylet::loan(coverBroker.key, SeqProxy::rawSequence(1)),
            .loanC = keylet::loan(fixture.brokerKeylet.key, SeqProxy::rawSequence(2)),
        };
        std::uint32_t const oneDay = 24 * 60 * 60;
        // Loan A's first payment is paid 800 days past its grace period. With
        // fixLendingProtocolV1_2 a late payment charges the principal still outstanding after it
        // for at most one interval past the due date, so loan A's interval spans the overdue
        // time: its one late payment then charges late interest on all of its principal for all
        // of it. Loans B and C start one day before loan A's due date, as if loan A's interval
        // were one day.
        std::uint32_t const loanAOverdue = kDefaultCoverGrace + (800 * oneDay);
        createZeroInterestLoan(
            env,
            fixture,
            fixture.brokerKeylet,
            Number{700'000'000'000'000LL},
            5,
            loanAOverdue + oneDay,
            lending::kMaxLateInterestRate);
        auto const loanASle = env.le(loanA);
        if (!BEAST_EXPECT(loanASle))
            return setup;
        std::uint32_t const dueDate = loanASle->at(sfNextPaymentDueDate);
        env.close(NetClock::time_point{NetClock::duration{dueDate - oneDay}});
        createZeroInterestLoan(
            env, fixture, coverBroker, principalB, paymentTotalB, oneDay, TenthBips32(0));
        createZeroInterestLoan(
            env,
            fixture,
            fixture.brokerKeylet,
            Number{2},
            kLoanCInstallments,
            oneDay,
            TenthBips32(0));

        // Loan A's late payment coarsens the vault.
        env.close(NetClock::time_point{NetClock::duration{dueDate + loanAOverdue}});
        env(loan::pay(
            accounts.depositor,
            loanA.key,
            asset(Number{7'000'000'000'000'000LL}).value(),
            tfLoanLatePayment));
        env.close();
        expectCoarsened(env, fixture.vaultKeylet);
        return setup;
    }

    // Moves AssetsAvailable to exactly 999,999,999,999,999.9: a withdrawal lands it just under 1
    // below the target, then loan C's installments of 0.1 make up the rest. A share is worth too
    // much to reach the target by withdrawing alone.
    void
    moveAvailableToTarget(
        test::jtx::Env& env,
        DefaultCoverVault const& setup,
        AssetAccounts const& accounts)
    {
        using namespace std::chrono_literals;

        auto const& asset = accounts.asset;
        auto const& vaultKeylet = setup.fixture.vaultKeylet;
        env.close(setup.fixture.redemptionDate + 1s);
        Number const withdrawal =
            snapshotVault(env, vaultKeylet, asset).available - defaultCoverTarget() + Number{1};
        env(setup.fixture.vault.withdraw(
            {.depositor = accounts.depositor, .id = vaultKeylet.key, .amount = asset(withdrawal)}));
        env.close();

        // Loan C is late by now, and its LateInterestRate is 0.
        for (int i = 0; i < kLoanCInstallments &&
             snapshotVault(env, vaultKeylet, asset).available < defaultCoverTarget();
             ++i)
        {
            env(test::jtx::loan::pay(
                accounts.depositor,
                setup.loanC.key,
                asset(Number(1, -1)).value(),
                tfLoanLatePayment));
            env.close();
        }
        BEAST_EXPECT(snapshotVault(env, vaultKeylet, asset).available == defaultCoverTarget());
    }

    DefaultOutcome
    defaultLoanB(test::jtx::Env& env, DefaultCoverVault const& setup, AssetAccounts const& accounts)
    {
        auto const& vaultKeylet = setup.fixture.vaultKeylet;
        auto const vaultBefore = env.le(vaultKeylet);
        auto const brokerBefore = env.le(setup.coverBroker);
        if (!BEAST_EXPECT(vaultBefore) || !BEAST_EXPECT(brokerBefore))
            return {};
        Number const availableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const coverBefore = brokerBefore->at(sfCoverAvailable);
        Number const totalBefore = getAssetsTotal(vaultBefore);

        env(test::jtx::loan::manage(accounts.owner, setup.loanB.key, tfLoanDefault),
            test::jtx::Ter(tesSUCCESS));
        env.close();

        auto const vaultAfter = env.le(vaultKeylet);
        auto const brokerAfter = env.le(setup.coverBroker);
        auto const loanAfter = env.le(setup.loanB);
        if (!BEAST_EXPECT(vaultAfter) || !BEAST_EXPECT(brokerAfter) || !BEAST_EXPECT(loanAfter))
            return {};
        BEAST_EXPECT(loanAfter->isFlag(lsfLoanDefault));
        Number const availableAfter = vaultAfter->at(sfAssetsAvailable);
        Number const coverAfter = brokerAfter->at(sfCoverAvailable);
        checkVaultLoanSums(
            env, setup.fixture, {setup.loanA, setup.loanB, setup.loanC}, "default cover round-up");
        return {
            .coverPaid = coverBefore - coverAfter,
            .vaultCredit = availableAfter - availableBefore,
            .availableAfter = availableAfter,
            .exactTotalBefore = totalBefore,
            .exactTotalAfter = getAssetsTotal(vaultAfter),
            .coverAvailableAfter = coverAfter,
        };
    }

    // AssetsAvailable + 1 crosses 10^15, where the grid becomes 1. Flooring the cover would pay
    // only 0.1 of a principal of 1. Rounding up pays 1.1, so the vault loses nothing.
    void
    testDefaultCoverRoundsUpAcrossPowerOfTen()
    {
        testcase("Lending: a default's cover rounds up when AssetsAvailable + cover crosses 10^15");

        using namespace test::jtx;
        Env env(*this, features());
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup = setupDefaultCoverVault(
            env, accounts, percentageToTenthBips(100), Number{5}, Number{1}, 1);
        moveAvailableToTarget(env, setup, accounts);

        auto const out = defaultLoanB(env, setup, accounts);
        // 999,999,999,999,999.9 + 1 is 1,000,000,000,000,000.9, rounded up to the grid of 1.
        Number const expectedCover = Number{1, 15} + Number{1} - defaultCoverTarget();
        BEAST_EXPECT(expectedCover == Number(11, -1));
        BEAST_EXPECT(out.coverPaid == expectedCover);
        BEAST_EXPECT(out.vaultCredit == out.coverPaid);
        // The vault is made whole: it gets at least the principal, less than one grid unit more.
        BEAST_EXPECT(out.coverPaid >= Number{1});
        BEAST_EXPECT(out.coverPaid - Number{1} < Number{1});
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number(1, -1));
        BEAST_EXPECT(out.coverAvailableAfter == Number(39, -1));
    }

    // A cover of 0.5 is below one unit of the grid of 1. Flooring it would pay nothing and the
    // vault would write off the whole principal. Rounding up pays 1.
    void
    testDefaultCoverRoundsUpBelowOneGridUnit()
    {
        testcase("Lending: a default's cover below one grid unit rounds up, not to zero");

        using namespace test::jtx;
        Env env(*this, features());
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup = setupDefaultCoverVault(
            env, accounts, percentageToTenthBips(100), Number{5}, Number{5, -1}, 5);

        auto const out = defaultLoanB(env, setup, accounts);
        BEAST_EXPECT(out.coverPaid == Number{1});
        BEAST_EXPECT(out.vaultCredit == out.coverPaid);
        // The cover is at least the principal of 0.5 and less than one grid unit above it.
        BEAST_EXPECT(out.coverPaid >= Number(5, -1));
        BEAST_EXPECT(out.coverPaid - Number(5, -1) < Number{1});
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number(5, -1));
        BEAST_EXPECT(out.coverAvailableAfter == Number{4});
    }

    // Without fixLendingProtocolV1_2, on a FixedPrecision vault created under LendingProtocolV1_3,
    // the cover of 0.5 floors to the grid of 1 as in 3.5.0: the broker pays nothing and the vault
    // writes off the whole principal.
    void
    testDefaultCoverBelowOneGridUnitFloorsWithoutFix()
    {
        testcase(
            "Lending: without fixLendingProtocolV1_2, a default's cover below one grid unit "
            "floors");

        using namespace test::jtx;
        Env env(*this, fixedPrecisionAsIn350(features()));
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup = setupDefaultCoverVault(
            env, accounts, percentageToTenthBips(100), Number{5}, Number{5, -1}, 5);
        BEAST_EXPECT(
            getVaultVersion(env.le(setup.fixture.vaultKeylet)) == VaultVersion::FixedPrecision);

        auto const out = defaultLoanB(env, setup, accounts);
        BEAST_EXPECT(out.coverPaid == beast::kZero);
        BEAST_EXPECT(out.vaultCredit == beast::kZero);
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number(-5, -1));
        BEAST_EXPECT(out.coverAvailableAfter == Number{5});
    }

    // The broker holds only 9.999% cover: CoverAvailable is 0.1 and the cover is 0.09999. The cover
    // rounds up to the whole 0.1. The vault still loses 0.9 of the principal of 1, because the
    // broker only holds 9.999% cover. Rounding up also lifts AssetsAvailable to exactly 10^15,
    // which is on the coarser grid; the default succeeds.
    void
    testDefaultCoverRoundsUpToCoverAvailable()
    {
        testcase(
            "Lending: a default's cover under one unit pays its whole CoverAvailable; the vault "
            "still loses what the cover rate does not hold");

        using namespace test::jtx;
        Env env(*this, features());
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup =
            setupDefaultCoverVault(env, accounts, TenthBips32(9'999), Number{1, -1}, Number{1}, 1);
        moveAvailableToTarget(env, setup, accounts);
        auto const vaultBefore = env.le(setup.fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultBefore))
            return;
        BEAST_EXPECT(scale(Number{vaultBefore->at(sfAssetsAvailable)}, accounts.asset) == -1);

        auto const out = defaultLoanB(env, setup, accounts);
        BEAST_EXPECT(out.coverPaid == Number(1, -1));
        BEAST_EXPECT(out.vaultCredit == out.coverPaid);
        BEAST_EXPECT(out.coverAvailableAfter == Number{0});
        // The principal of 1 is written off and only 0.1 comes back: the vault loses 0.9.
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number(-9, -1));
        // 999,999,999,999,999.9 + 0.09999 rounds up to 10^15, which is on the coarser grid.
        BEAST_EXPECT(out.availableAfter == Number(1, 15));
        auto const vaultAfter = env.le(setup.fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultAfter))
            return;
        BEAST_EXPECT(
            scale(Number{vaultAfter->at(sfAssetsAvailable)}, accounts.asset) >
            getVaultBaseScale(vaultAfter));
    }

    // CoverAvailable equals the formula's cover, so it cannot pay the rounded-up amount. The
    // default falls back to the floor, as before the change.
    void
    testDefaultCoverFallsBackToFloor()
    {
        testcase("Lending: a default's cover falls back to the floor when CoverAvailable is short");

        using namespace test::jtx;
        Env env(*this, features());
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup = setupDefaultCoverVault(
            env, accounts, percentageToTenthBips(100), Number{1}, Number{1}, 1);
        moveAvailableToTarget(env, setup, accounts);

        auto const out = defaultLoanB(env, setup, accounts);
        // The rounded-up cover would be 1.1, more than the 1 held, so the floor pays 0.1.
        BEAST_EXPECT(out.coverPaid == Number(1, -1));
        BEAST_EXPECT(out.vaultCredit == out.coverPaid);
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number(-9, -1));
        BEAST_EXPECT(out.coverAvailableAfter == Number(9, -1));
    }

    // A cover below the grid of AssetsAvailable that CoverAvailable cannot round up: the cover is
    // 0.09999 and CoverAvailable is 0.1, but AssetsAvailable is on a grid of 1, so the rounded-up
    // cover would be 1. The cover is floored to nothing, and the credit is not negative.
    void
    testDefaultCoverFloorsWhenCoverAvailableIsShort()
    {
        testcase(
            "Lending: a default's cover below one grid unit is floored when CoverAvailable cannot "
            "pay the round-up");

        using namespace test::jtx;
        Env env(*this, features());
        auto const accounts = setupDefaultCoverIou(env);
        auto const setup =
            setupDefaultCoverVault(env, accounts, TenthBips32(9'999), Number(1, -1), Number{1}, 1);

        auto const out = defaultLoanB(env, setup, accounts);
        BEAST_EXPECT(out.coverPaid == Number{0});
        BEAST_EXPECT(out.vaultCredit == Number{0});
        BEAST_EXPECT(out.coverAvailableAfter == Number(1, -1));
        BEAST_EXPECT(out.exactTotalAfter - out.exactTotalBefore == Number{-1});
    }

    // A cover of 0.5 (1% minimum and 50% liquidation of a DebtTotal of 100) on an integral asset
    // rounds up to one whole unit, which CoverAvailable can pay.
    void
    checkDefaultCoverRoundsUpOnIntegral(
        test::jtx::Env& env,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        PrettyAsset const& asset,
        std::string const& label)
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1'000},
            std::chrono::seconds{1'000'000},
            std::nullopt,
            percentageToTenthBips(1),
            percentageToTenthBips(50));
        env(coverDeposit(owner, fixture.brokerKeylet.key, asset(1).value()));
        env.close();

        auto const loanKeylet = openLoan(env, fixture, Number{100}, 1);
        auto const brokerBefore = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerBefore))
            return;
        BEAST_EXPECT(brokerBefore->at(sfDebtTotal) == Number{100});
        BEAST_EXPECT(brokerBefore->at(sfCoverAvailable) == Number{1});
        closePastGrace(env, loanKeylet);

        auto const before = snapshotVault(env, fixture.vaultKeylet, asset);
        env(manage(owner, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
        auto const brokerAfter = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerAfter))
            return;
        Number const coverPaid{1};
        BEAST_EXPECT(brokerAfter->at(sfCoverAvailable) == Number{1} - coverPaid);
        BEAST_EXPECT(after.available - before.available == coverPaid);
        checkVaultLoanSums(env, fixture, {loanKeylet}, label + " default cover round-up");
    }

    void
    testDefaultCoverRoundsUpOnIntegral()
    {
        using namespace test::jtx;

        {
            testcase("Lending: an XRP default's cover below one drop rounds up to one drop");

            Account const owner{"owner"};
            Account const depositor{"depositor"};
            PrettyAsset const asset = xrpIssue();

            Env env(*this, features());
            env.fund(XRP(1'000'000), owner, depositor);
            env.close();

            checkDefaultCoverRoundsUpOnIntegral(env, owner, depositor, asset, "XRP");
        }

        {
            testcase("Lending: an MPT default's cover below one unit rounds up to one unit");

            Env env(*this, features());
            auto const [issuer, owner, depositor, asset] =
                setupMpt(env, {.maxAmt = 100'000, .withDepositor = true, .holderFunds = 1'000});
            env(pay(issuer, owner, asset(1)));
            env.close();

            checkDefaultCoverRoundsUpOnIntegral(env, owner, depositor, asset, "MPT");
        }
    }

    // Runs a default with a cover of 0.33333 (100% minimum, 33.333% liquidation, principal 1) on a
    // Legacy or CashBasis vault and returns how much First-Loss Capital it took.
    Number
    defaultCoverOnNonFixedVault(FeatureBitset const& features, VaultVersion version)
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;

        Env env(*this, features);
        auto const accounts = setupIou(
            env, {.depositorTrust = 30'000'000, .depositorFunds = 10'000'000, .ownerFunds = 100});
        auto const& asset = accounts.asset;
        TenthBips32 const coverRateLiquidation{33'333};

        // CashBasis needs a closed-ended Vault under a LoanBroker; Legacy has none.
        Keylet brokerKeylet =
            keylet::loanBroker(accounts.owner.id(), SeqProxy::rawSequence(env.seq(accounts.owner)));
        Keylet vaultKeylet = brokerKeylet;  // Set below.
        Keylet loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
        if (version == VaultVersion::CashBasis)
        {
            auto const fixture = setupLendingVault(
                env,
                accounts.owner,
                accounts.depositor,
                asset,
                Number{1'000},
                std::chrono::seconds{1'000'000},
                std::nullopt,
                percentageToTenthBips(100),
                coverRateLiquidation);
            vaultKeylet = fixture.vaultKeylet;
            brokerKeylet = fixture.brokerKeylet;
            env(coverDeposit(accounts.owner, brokerKeylet.key, asset(5).value()));
            env.close();
            loanKeylet = openLoan(env, fixture, Number{1}, 1);
        }
        else
        {
            Vault const vault{env};
            auto const [vaultTx, legacyVaultKeylet] = vault.create({
                .owner = accounts.owner,
                .asset = asset,
            });
            vaultKeylet = legacyVaultKeylet;
            env(vaultTx);
            env.close();
            env(vault.deposit({
                .depositor = accounts.depositor,
                .id = vaultKeylet.key,
                .amount = asset(1'000),
            }));
            env.close();
            brokerKeylet = keylet::loanBroker(
                accounts.owner.id(), SeqProxy::rawSequence(env.seq(accounts.owner)));
            loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
            env(set(accounts.owner, vaultKeylet.key),
                kCoverRateMinimum(percentageToTenthBips(100)),
                kCoverRateLiquidation(coverRateLiquidation));
            env.close();
            env(coverDeposit(accounts.owner, brokerKeylet.key, asset(5).value()));
            env.close();
            env(loan::set(accounts.depositor, brokerKeylet.key, Number{1}),
                kInterestRate(TenthBips32(0)),
                kGracePeriod(kDefaultCoverGrace),
                kPaymentInterval(120),
                kPaymentTotal(1),
                Sig(sfCounterpartySignature, accounts.owner),
                Fee(env.current()->fees().base * 2));
            env.close();
        }
        auto const vaultSle = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return Number{0};
        BEAST_EXPECT(getVaultVersion(vaultSle) == version);
        closePastGrace(env, loanKeylet);

        auto const brokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerBefore))
            return Number{0};
        Number const coverBefore = brokerBefore->at(sfCoverAvailable);
        env(manage(accounts.owner, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();
        auto const brokerAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerAfter))
            return Number{0};
        return coverBefore - Number(brokerAfter->at(sfCoverAvailable));
    }

    // Legacy and CashBasis vaults do not round the cover up: the cover is the formula's 0.33333,
    // which a round-up to a grid would change.
    void
    testDefaultCoverUnchangedOnLegacyAndCashBasis()
    {
        using namespace test::jtx;

        auto const base = testableAmendments();
        struct Case
        {
            char const* name = "";
            FeatureBitset features;
            VaultVersion version = VaultVersion::Legacy;
        };
        std::array<Case, 2> const cases{
            Case{
                .name = "Legacy",
                .features = base - featureLendingProtocolV1_1 - featureLendingProtocolV1_3,
                .version = VaultVersion::Legacy,
            },
            Case{
                .name = "CashBasis",
                // Keeps the Vault CashBasis once FixedPrecision moves to fixLendingProtocolV1_2.
                .features = withoutFixedPrecision(base),
                .version = VaultVersion::CashBasis,
            },
        };
        for (auto const& c : cases)
        {
            testcase(
                std::string("Lending: a default's cover is the formula's on a ") + c.name +
                " vault");

            BEAST_EXPECT(defaultCoverOnNonFixedVault(c.features, c.version) == Number(33'333, -5));
        }
    }

    // Like VaultFixedPrecisionBase::setupMpt, but the issuance also allows
    // clawback (tfMPTCanClawback), needed for VaultClawback against an MPT
    // vault asset. Only the owner and depositor are funded; the depositor
    // holds the balance and is the vault's sole depositor.
    static AssetAccounts
    setupClawbackMpt(test::jtx::Env& env, std::uint64_t maxAmt, std::uint64_t holderFunds)
    {
        using namespace test::jtx;

        AssetAccounts a;
        env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor);
        env.close();

        MPTTester mpt{env, a.issuer, kMptInitNoFund};
        mpt.create({.maxAmt = maxAmt, .flags = tfMPTCanTransfer | tfMPTCanClawback});
        a.asset = mpt.issuanceID();
        mpt.authorize({.account = a.owner});
        mpt.authorize({.account = a.depositor});
        env(pay(a.issuer, a.depositor, a.asset(holderFunds)));
        env.close();
        return a;
    }

    // A sole holder's shares are priced without the unrealized-loss
    // discount, for VaultWithdraw and VaultClawback alike, so the smallest
    // amount either can take is one full share's value. A request
    // below that truncates to zero shares and is refused with
    // tecPRECISION_LOSS. This is share granularity, by design.
    void
    testSoleHolderClawbackBelowOneShareIsPrecisionLoss()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("sole-holder VaultClawback below one share's value is tecPRECISION_LOSS");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupClawbackMpt(env, 1'000'000, 900'000);

        // Deposit two MPT into an empty vault, exactly matching the scenario: the
        // sole holder owns exactly 2 integral shares. Ten doubling cycles (100%
        // interest, single payment, repaid in full each time) grow AssetsTotal
        // without ever touching the share count -- the "originate, repay, and
        // delete...loans that grow the vault" step this scenario depends on. The
        // exact multiplier does not need to match any particular target, only the
        // mechanism: a sole holder with an integral share count small enough that
        // pricing without the loss discount truncates a liquid partial request to zero shares.
        auto const fixture = setupLendingVault(
            env, owner, depositor, asset, Number{2}, std::chrono::seconds{400'000'000});
        compoundVaultBySoleHolderLoanCycles(env, fixture, depositor, asset, 10);

        auto const vaultSle0 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        BEAST_EXPECT(Number(vaultSle0->at(sfAssetsDeployed)) == beast::kZero);
        std::uint64_t const grownTotal = toU64(vaultSle0, sfAssetsAvailable);
        BEAST_EXPECT(grownTotal >= 512);

        auto const shareMPTID = vaultSle0->at(sfShareMPTID);
        auto const issuance0 = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(issuance0))
            return;
        BEAST_EXPECT(issuance0->getFieldU64(sfOutstandingAmount) == 2);

        // Originate a loan for half the grown vault and impair it fully:
        // AssetsAvailable stays liquid at (grownTotal - principal), and
        // LossUnrealized == AssetsDeployed == principal is the illiquid half,
        // matching a liquid/illiquid split (AssetsAvailable=898,
        // LossUnrealized=902, AssetsTotal=1800) sized to the same mechanism.
        std::uint64_t const principal = grownTotal / 2;
        auto const loanKeylet =
            openLoan(env, fixture, Number{static_cast<std::int64_t>(principal)}, 3);
        impairWhenLate(env, owner, loanKeylet);

        auto const vaultSle1 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle1))
            return;
        std::uint64_t const available = toU64(vaultSle1, sfAssetsAvailable);
        BEAST_EXPECT(available == grownTotal - principal);
        BEAST_EXPECT(toU64(vaultSle1, sfAssetsDeployed) == principal);
        BEAST_EXPECT(toU64(vaultSle1, sfLossUnrealized) == principal);
        BEAST_EXPECT(getAssetsTotal(vaultSle1) == Number{static_cast<std::int64_t>(grownTotal)});

        // Half of the liquid balance is less than one share's value without the
        // loss discount (grownTotal / 2), so it converts to zero shares.
        std::uint64_t const requested = available / 2;
        if (!BEAST_EXPECT(requested > 0))
            return;
        BEAST_EXPECT(2 * requested < grownTotal);

        env(fixture.vault.clawback({
                .issuer = issuer,
                .id = fixture.vaultKeylet.key,
                .holder = depositor,
                .amount = asset(requested).value(),
            }),
            Ter(tecPRECISION_LOSS));
        env.close();

        auto const vaultSleAfter = env.le(fixture.vaultKeylet);
        auto const issuanceAfter = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(vaultSleAfter) || !BEAST_EXPECT(issuanceAfter))
            return;
        BEAST_EXPECT(toU64(vaultSleAfter, sfAssetsAvailable) == available);
        BEAST_EXPECT(issuanceAfter->getFieldU64(sfOutstandingAmount) == 2);

        checkVaultLoanSums(
            env, fixture, {loanKeylet}, "testSoleHolderClawbackBelowOneShareIsPrecisionLoss");
    }

    // A clawback worth more than AssetsAvailable is clamped to the
    // whole shares AssetsAvailable can pay for. Here the request is two
    // shares' worth and the vault holds one share's worth in cash.
    void
    testSoleHolderClawbackClampsToWholeShares()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("sole-holder VaultClawback above AssetsAvailable is clamped to whole shares");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupClawbackMpt(env, 1'000'000, 900'000);

        auto const fixture = setupLendingVault(
            env, owner, depositor, asset, Number{2}, std::chrono::seconds{400'000'000});
        compoundVaultBySoleHolderLoanCycles(env, fixture, depositor, asset, 10);

        auto const vaultSle0 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        std::uint64_t const grownTotal = toU64(vaultSle0, sfAssetsAvailable);
        std::uint64_t const principal = grownTotal / 2;
        auto const loanKeylet =
            openLoan(env, fixture, Number{static_cast<std::int64_t>(principal)}, 3);
        impairWhenLate(env, owner, loanKeylet);

        auto const shareMPTID = vaultSle0->at(sfShareMPTID);
        auto const vaultSle1 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle1))
            return;
        std::uint64_t const available = toU64(vaultSle1, sfAssetsAvailable);
        BEAST_EXPECT(available == grownTotal - principal);

        // Two shares' worth, without the loss discount, is the whole AssetsTotal.
        env(fixture.vault.clawback({
                .issuer = issuer,
                .id = fixture.vaultKeylet.key,
                .holder = depositor,
                .amount = asset(grownTotal).value(),
            }),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultSleAfter = env.le(fixture.vaultKeylet);
        auto const issuanceAfter = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(vaultSleAfter) || !BEAST_EXPECT(issuanceAfter))
            return;
        // One share burned, one share's worth recovered.
        BEAST_EXPECT(issuanceAfter->getFieldU64(sfOutstandingAmount) == 1);
        BEAST_EXPECT(toU64(vaultSleAfter, sfAssetsAvailable) == available - (grownTotal / 2));
        BEAST_EXPECT(toU64(vaultSleAfter, sfAssetsDeployed) == principal);

        checkVaultLoanSums(env, fixture, {loanKeylet}, "testSoleHolderClawbackClampsToWholeShares");
    }

    // Control case: the full/burn-all clawback path the sole-holder waiver
    // was designed for still clamps to AssetsAvailable, per
    // testLendingFullClawbackClampsInsteadOfHasObligations, on the same
    // liquid/illiquid split constructed above -- so the partial-request
    // failure above is not a regression of the full-recovery path the
    // waiver was meant to fix.
    void
    testSoleHolderFullClawbackClampsWithLiquidAndIlliquidSplit()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "sole-holder full VaultClawback on a liquid/illiquid split still "
            "clamps to AssetsAvailable instead of tecHAS_OBLIGATIONS");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupClawbackMpt(env, 1'000'000, 900'000);

        auto const fixture = setupLendingVault(
            env, owner, depositor, asset, Number{2}, std::chrono::seconds{400'000'000});
        compoundVaultBySoleHolderLoanCycles(env, fixture, depositor, asset, 10);

        auto const vaultSle0 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        std::uint64_t const grownTotal = toU64(vaultSle0, sfAssetsAvailable);
        std::uint64_t const principal = grownTotal / 2;
        auto const loanKeylet =
            openLoan(env, fixture, Number{static_cast<std::int64_t>(principal)}, 3);
        impairWhenLate(env, owner, loanKeylet);

        auto const shareMPTID = vaultSle0->at(sfShareMPTID);
        auto const issuanceBefore = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(issuanceBefore))
            return;
        BEAST_EXPECT(issuanceBefore->getFieldU64(sfOutstandingAmount) == 2);

        env(fixture.vault.clawback(
                {.issuer = issuer, .id = fixture.vaultKeylet.key, .holder = depositor}),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultSleAfter = env.le(fixture.vaultKeylet);
        auto const issuanceAfter = env.le(keylet::mptokenIssuance(shareMPTID));
        if (!BEAST_EXPECT(vaultSleAfter) || !BEAST_EXPECT(issuanceAfter))
            return;
        BEAST_EXPECT(toU64(vaultSleAfter, sfAssetsAvailable) == 0);
        BEAST_EXPECT(toU64(vaultSleAfter, sfAssetsDeployed) == principal);
        // Shares are left behind rather than burning every share while AssetsDeployed
        // is non-zero (VaultClawback::doApply's tecHAS_OBLIGATIONS guard).
        std::uint64_t const sharesAfter = issuanceAfter->getFieldU64(sfOutstandingAmount);
        // A clamped partial clawback can only ever leave the sole holder's
        // single remaining share outstanding.
        BEAST_EXPECT(sharesAfter == 1);

        checkVaultLoanSums(
            env,
            fixture,
            {loanKeylet},
            "testSoleHolderFullClawbackClampsWithLiquidAndIlliquidSplit");
    }

    void
    testDefaultCoverUnderOneUnitOnAllNinesAvailable()
    {
        using namespace test::jtx;
        using namespace loan;
        using namespace loan_broker;
        using namespace lending;

        testcase(
            "Lending: a default's cover just under one ulp on an all-nines "
            "AssetsAvailable pays one base unit, not a negative credit");

        // An issuer with trust line clawback enabled, a depositor holding
        // 10,000,000 USD, and a broker owner holding 100 USD for cover.
        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(
            env,
            {
                .clawback = true,
                .depositorTrust = 30'000'000,
                .ownerTrust = 1'000,
                .depositorFunds = 10'000'000,
                .ownerFunds = 100,
            });

        // A closed-ended vault at Scale 10 with a 15-year investment window
        // and 899,999 USD deposited. The Open limit at this scale is 900,000
        // and the all-nines 16-digit AssetsAvailable at the base grid is
        // 999,999.9999999999, so the vault must grow past the Open limit
        // through late interest before it can reach the target.
        std::uint8_t const scale = 10;
        std::chrono::seconds const investmentWindow{15 * 365 * 24 * 60 * 60};
        // Both cover rates at one tenth of a basis point: cover = DebtTotal *
        // 1e-5 * 1e-5, so a DebtTotal in [0.995, 1) gives a cover in
        // [9.95e-11, 1e-10): under one unit of the base grid, but close enough
        // that its sum with AssetsAvailable rounds up to the next power of ten.
        TenthBips32 const coverRate{1};
        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{899'999},
            investmentWindow,
            scale,
            coverRate,
            coverRate);
        auto const& vaultKeylet = fixture.vaultKeylet;
        auto const& brokerKeylet = fixture.brokerKeylet;

        env(coverDeposit(owner, brokerKeylet.key, asset(100).value()));
        env.close();

        // The target: all nines across 16 digits at the base grid.
        Number const target{9'999'999'999'999'999LL, -10};
        std::uint32_t const gracePeriod = 60;

        // Loan A, the coarsening loan: one late payment clears it from
        // DebtTotal while its penalty interest pushes AssetsAvailable past
        // 1,000,000.
        Number const loanAPrincipal{700'000};
        auto const loanAKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
        env(set(depositor, brokerKeylet.key, loanAPrincipal),
            kInterestRate(TenthBips32(0)),
            kLateInterestRate(kMaxLateInterestRate),
            kGracePeriod(gracePeriod),
            kPaymentInterval(120),
            kPaymentTotal(1),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();

        // Loan B, the defaulting loan: still current when the overpayment
        // lands.
        std::uint32_t const thousandDays = 1000 * 24 * 60 * 60;
        Number const loanBPrincipal{100};
        auto const loanBKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(2));
        env(set(depositor, brokerKeylet.key, loanBPrincipal, tfLoanOverpayment),
            kInterestRate(TenthBips32(0)),
            kGracePeriod(gracePeriod),
            kPaymentInterval(thousandDays),
            kPaymentTotal(2),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const loanASle = env.le(loanAKeylet);
        if (!BEAST_EXPECT(loanASle))
            return;
        std::uint32_t const loanADueDate = loanASle->at(sfNextPaymentDueDate);
        env.close(
            NetClock::time_point{NetClock::duration{loanADueDate + gracePeriod}} +
            std::chrono::seconds{800 * 24 * 60 * 60});
        env(pay(depositor, loanAKeylet.key, asset(loanAPrincipal * 10).value(), tfLoanLatePayment));
        env.close();
        Number const availableAfterLoanA = snapshotVault(env, vaultKeylet, asset).available;

        // Claw back to about target - 99.003, so the overpayment below leaves
        // Loan B's principal, which is also DebtTotal, in [0.995, 1).
        Number const clawbackTarget = target - Number{99'003, -3};
        env(fixture.vault.clawback({
            .issuer = issuer,
            .id = vaultKeylet.key,
            .holder = depositor,
            .amount = asset(availableAfterLoanA - clawbackTarget).value(),
        }));
        env.close();

        // A zero-interest overpayment credits the vault by exactly the amount
        // paid, so AssetsAvailable lands on the target.
        Number const availableAfterClawback = snapshotVault(env, vaultKeylet, asset).available;
        env(
            pay(depositor,
                loanBKeylet.key,
                asset(target - availableAfterClawback).value(),
                tfLoanOverpayment));
        env.close();

        auto const brokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerBefore))
            return;
        Number const debtTotal = brokerBefore->at(sfDebtTotal);
        BEAST_EXPECT(debtTotal >= Number(995, -3) && debtTotal < Number{1});
        auto const before = snapshotVault(env, vaultKeylet, asset);
        BEAST_EXPECT(before.available == target);
        Account const brokerAccount{"broker", brokerBefore->at(sfAccount)};
        Number const coverBefore = brokerBefore->at(sfCoverAvailable);
        Number const brokerBalanceBefore = env.balance(brokerAccount, asset).value();

        closePastGrace(env, loanBKeylet);

        // The cover rounds up on the vault's grid, so it pays one base unit (1e-10).
        env(manage(owner, loanBKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        auto const loanBAfter = env.le(loanBKeylet);
        if (!BEAST_EXPECT(loanBAfter))
            return;
        BEAST_EXPECT(loanBAfter->isFlag(lsfLoanDefault));
        auto const after = snapshotVault(env, vaultKeylet, asset);
        Number const oneUnit{1, -10};
        BEAST_EXPECT(after.available - before.available == oneUnit);
        BEAST_EXPECT(after.vaultBalance - before.vaultBalance == oneUnit);
        auto const brokerAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerAfter))
            return;
        BEAST_EXPECT(coverBefore - Number(brokerAfter->at(sfCoverAvailable)) == oneUnit);
        BEAST_EXPECT(
            Number(env.balance(brokerAccount, asset).value()) == brokerBalanceBefore - oneUnit);
    }

    // A loan opened while the vault was at its base scale defaults after the vault coarsened. A
    // deposit cannot coarsen a FixedPrecision vault (the Open-zone guard refuses it), so the
    // coarsening loan's late interest does it. The loan's principal has a digit at 1e-10, below
    // the coarsened vault's unit. With no cover the default drops AssetsDeployed by the whole
    // principal, AssetsAvailable does not move, and AssetsTotal equals AssetsAvailable plus
    // AssetsDeployed: no value is left behind in AssetsTotal.
    void
    testDefaultOffGridLoanOnCoarsenedVault()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: default of an off-grid loan on a coarsened vault leaves no phantom value");

        Env env(*this, features());
        auto const accounts = setupCoarsenIou(env);
        Number const principal{35'0000000007LL, -10};
        auto const coarsened = coarsenVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            {.loanPrincipal = Number{300'000}, .extraLoans = {ExtraLoan{.principal = principal}}});
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& loanKeylet = coarsened.loanKeylets[1];
        expectFixedPrecisionVault(env, coarsened.fixture);
        expectCoarsened(env, coarsened);
        BEAST_EXPECT(Number(env.le(loanKeylet)->at(sfPrincipalOutstanding)) == principal);

        auto const before = snapshotVault(env, vaultKeylet, accounts.asset);
        env(manage(accounts.owner, loanKeylet.key, tfLoanDefault));
        env.close();
        auto const after = snapshotVault(env, vaultKeylet, accounts.asset);

        BEAST_EXPECT(before.assetsDeployed - after.assetsDeployed == principal);
        BEAST_EXPECT(after.available == before.available);
        BEAST_EXPECT(after.vaultBalance == before.vaultBalance);
        BEAST_EXPECT(after.lossUnrealized == beast::kZero);
        BEAST_EXPECTS(
            after.total == after.available + after.assetsDeployed,
            "AssetsTotal " + to_string(after.total) + ", AssetsAvailable + AssetsDeployed " +
                to_string(after.available + after.assetsDeployed));
        // AssetsDeployed is the principal of the loans still open: nothing backs a phantom.
        auto const coarseningLoan = env.le(coarsened.loanKeylets[0]);
        if (!BEAST_EXPECT(coarseningLoan))
            return;
        BEAST_EXPECT(after.assetsDeployed == Number(coarseningLoan->at(sfPrincipalOutstanding)));
        checkVaultLoanSums(env, coarsened, "testDefaultOffGridLoanOnCoarsenedVault");
    }

    // A default's cover goes from the broker pseudo-account to the vault pseudo-account with a
    // plain send. The cover is half of 10% of a DebtTotal with a digit at 1e-10, finer than the
    // coarsened vault's trust line can hold. The vault pseudo-account's balance moves by exactly
    // as much as AssetsAvailable, and both stay equal: the cover is put on AssetsAvailable's grid
    // before it is sent.
    void
    testDefaultCoverOnCoarsenedVaultMatchesVaultBalance()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: an off-grid default cover moves the vault balance as AssetsAvailable");

        Env env(*this, features());
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = 30'000'000,
                .ownerTrust = 1'000'000,
                .depositorFunds = 10'000'000,
                .ownerFunds = 200'000,
            });
        Number const principal{50'000'0000000003LL, -10};
        auto const coarsened = coarsenVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = principal,
                            .paymentInterval = 1000 * 24 * 60 * 60,
                        },
                    },
                .coverRateMinimum = percentageToTenthBips(10),
                .coverRateLiquidation = percentageToTenthBips(50),
                .coverDeposit = Number{150'000},
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& brokerKeylet = coarsened.fixture.brokerKeylet;
        auto const& loanKeylet = coarsened.loanKeylets[1];
        expectFixedPrecisionVault(env, coarsened.fixture);
        expectCoarsened(env, coarsened);

        closePastGrace(env, loanKeylet);
        auto const brokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerBefore))
            return;
        Number const coverBefore = brokerBefore->at(sfCoverAvailable);
        // The cover the rates ask for has a digit below the vault's unit.
        Number const rateCover = Number(brokerBefore->at(sfDebtTotal)) * Number{5, -2};
        Number const liveUnit{1, getVaultScale(env.le(vaultKeylet))};
        BEAST_EXPECT(
            roundToAsset(accounts.asset.raw(), rateCover, getVaultScale(env.le(vaultKeylet))) !=
            rateCover);
        auto const before = snapshotVault(env, vaultKeylet, accounts.asset);

        env(manage(accounts.owner, loanKeylet.key, tfLoanDefault));
        env.close();

        auto const after = snapshotVault(env, vaultKeylet, accounts.asset);
        auto const brokerAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerAfter))
            return;
        Number const coverMoved = coverBefore - Number(brokerAfter->at(sfCoverAvailable));
        BEAST_EXPECT(coverMoved > beast::kZero);
        BEAST_EXPECT(abs(coverMoved - rateCover) < liveUnit);
        BEAST_EXPECT(
            after.available - before.available == after.vaultBalance - before.vaultBalance);
        BEAST_EXPECT(after.available - before.available == coverMoved);
        BEAST_EXPECT(after.available == after.vaultBalance);
        Account const brokerPseudo{"brokerPseudo", brokerAfter->at(sfAccount)};
        BEAST_EXPECT(
            Number(brokerAfter->at(sfCoverAvailable)) ==
            Number(env.balance(brokerPseudo, accounts.asset).value()));
        checkVaultLoanSums(env, coarsened, "testDefaultCoverOnCoarsenedVaultMatchesVaultBalance");
    }

public:
    void
    run() override
    {
        testLendingAssetsDeployedDefault();
        testDefaultRemovesOnlyThatLoansScheduledInterest();
        testLendingDefaultWithPartialCover();
        testBookkeepingFollowsTheLoan();
        testLendingDefaultOfImpairedLoan();
        testLendingImpairUnimpairDefault();
        for (AssetKind const kind : kAssetKinds)
        {
            testUnimpairLateLoanRejected(kind);
            testUnimpairLateLoanWithoutFix(kind);
        }
        testCoarsenedVaultDefaultWithPartialCover();
        testCoarsenedVaultMultipleDefaultsAndImpair();
        testCoarsenedVaultSmallAssetsDeployedFinalWithdrawalRejected();
        testCoarsenedVaultSmallAssetsDeployedFullClawbackRejected();
        testCoarsenedVaultDefaultCoverCrossesPowerOfTenUpward();
        testDefaultCoverRoundsOnCoarsenedBrokerGrid();
        testDefaultCoverRoundsUpAcrossPowerOfTen();
        testDefaultCoverRoundsUpBelowOneGridUnit();
        testDefaultCoverBelowOneGridUnitFloorsWithoutFix();
        testDefaultCoverRoundsUpToCoverAvailable();
        testDefaultCoverFallsBackToFloor();
        testDefaultCoverFloorsWhenCoverAvailableIsShort();
        testDefaultCoverRoundsUpOnIntegral();
        testDefaultCoverUnchangedOnLegacyAndCashBasis();
        testSoleHolderClawbackBelowOneShareIsPrecisionLoss();
        testSoleHolderClawbackClampsToWholeShares();
        testSoleHolderFullClawbackClampsWithLiquidAndIlliquidSplit();
        testDefaultCoverUnderOneUnitOnAllNinesAvailable();
        testCoverClawbackKeepsMinimumCover();
        testDefaultOffGridLoanOnCoarsenedVault();
        testDefaultCoverOnCoarsenedVaultMatchesVaultBalance();
    }

    // A clawback of all cover above the minimum built the clawed amount
    // rounding to nearest, so it could round up and leave CoverAvailable below
    // the minimum. With fixLendingProtocolV1_2 it rounds down. CashBasis has the same
    // bug without FixedPrecision's cover grid. Legacy vaults take the CashBasis
    // path but cannot be closed-ended, which this broker setup needs.
    void
    testCoverClawbackKeepsMinimumCover()
    {
        using namespace test::jtx;

        struct VersionCase
        {
            char const* name;
            FeatureBitset features;
            VaultVersion version;
        };
        // Under fixLendingProtocolV1_2 LoanSet refuses loan B's fee, as it needs 17 digits, so
        // every vault is created without the fix and meets it after loan B, as an existing vault
        // does on the network. The FixedPrecision vault comes from LendingProtocolV1_3, as
        // in 3.5.0.
        std::vector<VersionCase> const versions{
            {
                .name = "CashBasis",
                .features = features() - featureLendingProtocolV1_3,
                .version = VaultVersion::CashBasis,
            },
            {
                .name = "FixedPrecision",
                .features = features() | featureLendingProtocolV1_3,
                .version = VaultVersion::FixedPrecision,
            },
        };
        for (auto const& v : versions)
        {
            for (bool const fix : {true, false})
            {
                testcase << "Cover clawback keeps the minimum cover: " << v.name
                         << (fix ? "" : " without fixLendingProtocolV1_2");

                Env env(*this, v.features - fixLendingProtocolV1_2);
                auto const [issuer, owner, depositor, asset] = setupIou(
                    env,
                    {
                        .clawback = true,
                        .depositorTrust = Number{3'000'000},
                        .ownerTrust = Number{20'000},
                        .ownerFunds = Number{10'001},
                    });

                // A vault at Scale 10 with 800,000, and a broker with a minimum cover
                // rate of 10% and 10,001 of cover.
                auto const fixture = setupLendingVault(
                    env,
                    owner,
                    depositor,
                    asset,
                    Number{800'000},
                    std::chrono::seconds{1'000'000},
                    10,
                    percentageToTenthBips(10),
                    percentageToTenthBips(100));
                Keylet const& broker = fixture.brokerKeylet;
                if (!BEAST_EXPECT(getVaultVersion(env.le(fixture.vaultKeylet)) == v.version))
                    continue;
                env(loan_broker::coverDeposit(owner, broker.key, asset(10'001).value()));
                env.close();

                // Loan A: 90,000 due in 60 s. Loan B: 10,000 in 2 daily installments
                // with a service fee of 2,000,000.
                Keylet const loanA =
                    openLoan(env, fixture, Number{90'000}, 1, {.paymentInterval = 60});
                Keylet const loanB = keylet::loan(broker.key, SeqProxy::rawSequence(2));
                env(loan::set(depositor, broker.key, Number{10'000}),
                    loan::kLoanServiceFee(Number{2'000'000}),
                    loan::kPaymentTotal(2),
                    loan::kPaymentInterval(24 * 60 * 60),
                    Sig(sfCounterpartySignature, owner),
                    Fee(env.current()->fees().base * 2));
                env.close();
                // LoanSet refuses B's fee under the fix, so B is created before it.
                if (fix)
                {
                    env.enableFeature(fixLendingProtocolV1_2);
                    env.close();
                }

                // Defaulting A takes 10,000 from the cover, leaving 1.
                defaultAfterGrace(env, owner, loanA);
                BEAST_EXPECT(env.le(broker)->at(sfCoverAvailable) == Number{1});

                // B's first instalment. The cover is below its minimum, so the fee
                // goes to the cover, which passes 10^16 base units.
                env(loan::pay(depositor, loanB.key, asset(2'005'000).value()));
                env.close();
                BEAST_EXPECT(env.le(broker)->at(sfCoverAvailable) == Number{2'000'001});

                // Loan C makes the minimum cover 500.1000000001.
                openLoan(env, fixture, Number{10'000'000'001LL, -10}, 1, {.paymentInterval = 60});
                Number const minimum = minimumBrokerCover(
                    env.le(broker)->at(sfDebtTotal),
                    percentageToTenthBips(10),
                    env.le(fixture.vaultKeylet));
                BEAST_EXPECT(minimum == (Number{5'001'000'000'001LL, -10}));

                // The issuer claws back all cover above the minimum.
                env(loan_broker::coverClawback(issuer), loan_broker::kLoanBrokerId(broker.key));
                env.close();
                // The clawed amount 1,999,500.8999999999 has 17 digits. The fix
                // rounds it down to 1,999,500.899999999; without it, it rounds up
                // to 1,999,500.9.
                Number const coverAvailable = env.le(broker)->at(sfCoverAvailable);
                Number const expected = fix ? Number{500'100'000'001LL, -9} : Number{5'001, -1};
                BEAST_EXPECTS(
                    coverAvailable == expected, "CoverAvailable is " + to_string(coverAvailable));
                BEAST_EXPECT((coverAvailable >= minimum) == fix);
            }
        }
    }
};

BEAST_DEFINE_TESTSUITE(LoanManageFixedPrecision, app, xrpl);

}  // namespace xrpl
