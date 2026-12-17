#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/trust.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <utility>

namespace xrpl {

// An instalment that is all management fee. Its vault part is exactly 0, so nothing is owed to the
// vault. Without fixLendingProtocolV1_2 LoanPay rejects it with tecPRECISION_LOSS, as in 3.5.0;
// there the schedule is rounded differently and loan A's fee-only instalment is the ninth
// (testFeeOnlyInstalmentWithoutFix). The other tests run with the fix, where it is the eleventh.
//
// AA = AssetsAvailable, AD = AssetsDeployed, YU = YieldUnrealized, TVO = TotalValueOutstanding,
// PO = PrincipalOutstanding, MFO = ManagementFeeOutstanding.
//
// 1. A vault at Scale 0 holds AA = 10^12. Its broker has ManagementFeeRate = 10%.
// 2. Loan A lends PO = 2 at InterestRate = 45.5% in 12 yearly installments. At LoanScale 0
//    TVO = 12 and MFO = 1.
// 3. With fixLendingProtocolV1_2 the management fee left after each instalment rounds up while
//    that leaves room for principal. Installments 1 to 9 are all interest, instalment 10 repays 1
//    of principal, and instalment 11, with two left, is the management fee and nothing else.
//    It all goes to the broker, so AA, AD and YU don't change, TVO and PaymentRemaining drop by
//    one, and the vault is not forgiven anything. A payment whose vault part is positive but
//    rounds to 0 is still rejected (LoanPayCoarsenedInstalment).
// 4. The same instalment paid late with LateInterestRate 0, and with an MPT, behaves the same.
// 5. The fee goes into CoverAvailable when the broker owner cannot receive it, and nothing moves
//    when the borrower is the broker owner, who would pay the fee to itself.
// 6. Paid late on an impaired loan it takes nothing off the vault's paper loss. The loss is only
//    cleared, in full, when the payment brings the loan up to date.
class LoanPayFeeOnlyInstalment_test : public LoanFixedPrecisionBase
{
    static constexpr std::uint8_t kScale = 0;
    static constexpr std::uint32_t kPaymentTotal = 12;
    static constexpr std::uint32_t kPaymentInterval = 365 * 24 * 60 * 60;
    static constexpr std::uint32_t kGracePeriod = 60;
    // Loan A's instalment that is all management fee, with and without fixLendingProtocolV1_2.
    static constexpr std::uint32_t kFeeOnlyInstalment = 11;
    static constexpr std::uint32_t kFeeOnlyInstalmentWithoutFix = 9;
    // More than the close time resolution.
    static constexpr NetClock::duration kSecondsBeforeDue{100};

    // Where the management fee of a fee-only instalment goes.
    enum class FeeTo { Owner, Cover, Self };

    // The values a fee-only instalment must leave alone or move by exactly one unit.
    struct Snapshot
    {
        Number totalValue{0};
        std::uint32_t paymentRemaining{0};
        Number managementFee{0};
        Number available{0};
        Number deployed{0};
        Number yield{0};
        Number debtTotal{0};
        Number owner{0};
        Number cover{0};
    };

    // Pays 1, the amount of every instalment.
    static TER
    payInstalment(
        test::jtx::Env& env,
        test::jtx::Account const& payer,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet,
        std::uint32_t flags = 0)
    {
        return submitAndClose(
            env, test::jtx::loan::pay(payer, loanKeylet.key, asset(Number{1}).value(), flags));
    }

    NetClock::time_point
    nextDueDate(test::jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return env.now();
        return NetClock::time_point{NetClock::duration{loanSle->at(sfNextPaymentDueDate)}};
    }

    // Pays loan A's installments before the fee-only one, each before its due date.
    // testFeeOnlyInstalment checks each of them. The broker owner holds none of the asset but
    // what it borrowed, so the depositor first gives it what these installments take.
    void
    payToFeeOnlyInstalment(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::Account const& payer,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet)
    {
        if (payer == fixture.owner)
        {
            env(test::jtx::pay(fixture.depositor, fixture.owner, asset(kFeeOnlyInstalment - 1)));
            env.close();
        }
        for (std::uint32_t instalment = 1; instalment < kFeeOnlyInstalment; ++instalment)
        {
            env.close(nextDueDate(env, loanKeylet) - kSecondsBeforeDue);
            BEAST_EXPECT(payInstalment(env, payer, asset, loanKeylet) == tesSUCCESS);
        }
    }

    Snapshot
    snapshot(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet)
    {
        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(fixture.vaultKeylet);
        auto const brokerSle = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(loanSle) || !BEAST_EXPECT(vaultSle) || !BEAST_EXPECT(brokerSle))
            return {};
        return {
            .totalValue = loanSle->at(sfTotalValueOutstanding),
            .paymentRemaining = loanSle->at(sfPaymentRemaining),
            .managementFee = loanSle->at(sfManagementFeeOutstanding),
            .available = vaultSle->at(sfAssetsAvailable),
            .deployed = vaultSle->at(sfAssetsDeployed),
            .yield = vaultSle->at(sfYieldUnrealized),
            .debtTotal = brokerSle->at(sfDebtTotal),
            .owner = Number{env.balance(fixture.owner, asset).value()},
            .cover = brokerSle->at(sfCoverAvailable),
        };
    }

    void
    logLoan(
        test::jtx::Env& env,
        Keylet const& loanKeylet,
        Keylet const& vaultKeylet,
        std::string const& label)
    {
        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(vaultKeylet);
        if (!BEAST_EXPECT(loanSle) || !BEAST_EXPECT(vaultSle))
            return;
        log << label << ": PaymentRemaining " << loanSle->at(sfPaymentRemaining) << ", TVO "
            << Number{loanSle->at(sfTotalValueOutstanding)} << ", PO "
            << Number{loanSle->at(sfPrincipalOutstanding)} << ", MFO "
            << Number{loanSle->at(sfManagementFeeOutstanding)} << ", AA "
            << Number{vaultSle->at(sfAssetsAvailable)} << std::endl;
    }

    // Pays one instalment of 1 and checks it. Every instalment takes one unit off TVO and
    // PaymentRemaining. A fee-only instalment pays the fee to feeTo and leaves the vault side and
    // DebtTotal alone. Any other instalment here is all principal and interest: the vault gets 1
    // and the broker nothing.
    void
    payAndCheck(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        test::jtx::Account const& payer,
        Keylet const& loanKeylet,
        std::uint32_t flags,
        bool feeOnly,
        std::string const& label,
        FeeTo feeTo = FeeTo::Owner)
    {
        auto const before = snapshot(env, fixture, asset, loanKeylet);
        TER const result = payInstalment(env, payer, asset, loanKeylet, flags);
        logLoan(env, loanKeylet, fixture.vaultKeylet, label + " returned " + transToken(result));
        if (!BEAST_EXPECTS(result == tesSUCCESS, label + " returned " + transToken(result)))
            return;

        auto const after = snapshot(env, fixture, asset, loanKeylet);
        BEAST_EXPECTS(before.totalValue - after.totalValue == 1, label + " TVO");
        BEAST_EXPECTS(before.paymentRemaining - after.paymentRemaining == 1, label + " remaining");
        if (feeOnly)
        {
            BEAST_EXPECTS(after.available == before.available, label + " AA");
            BEAST_EXPECTS(after.deployed == before.deployed, label + " AD");
            BEAST_EXPECTS(after.yield == before.yield, label + " YU");
            BEAST_EXPECTS(after.debtTotal == before.debtTotal, label + " DebtTotal");
            BEAST_EXPECTS(before.managementFee - after.managementFee == 1, label + " MFO");
            BEAST_EXPECTS(
                after.owner - before.owner == (feeTo == FeeTo::Owner ? 1 : 0), label + " owner");
            BEAST_EXPECTS(
                after.cover - before.cover == (feeTo == FeeTo::Cover ? 1 : 0), label + " cover");
        }
        else
        {
            BEAST_EXPECTS(after.available - before.available == 1, label + " AA");
            BEAST_EXPECTS(after.managementFee == before.managementFee, label + " MFO");
            BEAST_EXPECTS(after.owner == before.owner, label + " owner");
            BEAST_EXPECTS(after.cover == before.cover, label + " cover");
        }
    }

    // A vault of 10^12 under a broker with a ManagementFeeRate of 10%. The vault must be
    // FixedPrecision.
    LendingFixture
    setupFixture(
        test::jtx::Env& env,
        AssetAccounts const& accounts,
        std::optional<std::uint8_t> scale = kScale)
    {
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{(kPaymentTotal + 2) * std::uint64_t{kPaymentInterval}},
            scale,
            TenthBips32(0),
            TenthBips32(0),
            TenthBips16(10'000));
        expectFixedPrecisionVault(env, fixture);
        return fixture;
    }

    // Loan A, borrowed by the depositor unless another borrower is given.
    static Keylet
    openLoanA(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        std::optional<test::jtx::Account> const& borrower = std::nullopt)
    {
        return openLoan(
            env,
            fixture,
            Number{2},
            kPaymentTotal,
            {
                .interestRate = TenthBips32(45'500),
                .paymentInterval = kPaymentInterval,
                .gracePeriod = kGracePeriod,
                .borrower = borrower,
            });
    }

    // Opens loan A for the broker owner or the depositor, pays it up to the fee-only instalment,
    // lets missedDueDates due dates pass without a payment, and impairs the loan. Returns the
    // borrower with the loan's keylet.
    std::pair<test::jtx::Account, Keylet>
    setupImpairedLoanA(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        bool ownerBorrows,
        std::uint32_t missedDueDates)
    {
        test::jtx::Account const borrower = ownerBorrows ? fixture.owner : fixture.depositor;
        Keylet const loanKeylet = openLoanA(env, fixture, borrower);
        payToFeeOnlyInstalment(env, fixture, borrower, asset, loanKeylet);
        impairAfterMissedDueDates(env, fixture, {loanKeylet}, missedDueDates);
        return {borrower, loanKeylet};
    }

    // Funds the accounts for a vault of the given kind, which takes a deposit of 10^12. For XRP
    // that is 10^12 drops, so each account gets 3,000,000 XRP.
    static AssetAccounts
    setupAccounts(test::jtx::Env& env, AssetKind kind)
    {
        return setupAssetAccounts(
            env, kind, {.depositorFunds = 2'000'000'000'000ULL, .xrpFunds = 3'000'000});
    }

    // Only an IOU vault takes a Scale.
    LendingFixture
    setupFixture(test::jtx::Env& env, AssetAccounts const& accounts, AssetKind kind)
    {
        return setupFixture(
            env,
            accounts,
            kind == AssetKind::Iou ? std::optional<std::uint8_t>{kScale} : std::nullopt);
    }

    void
    testFeeOnlyInstalment()
    {
        testcase("An instalment that is all management fee can be paid");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, AssetKind::Iou);
        auto const& asset = accounts.asset;

        // 1. The vault and its broker. The Investment phase outlasts the loan.
        auto const fixture = setupFixture(env, accounts);

        // 2. Loan A.
        Keylet const loanA = openLoanA(env, fixture);
        logLoan(env, loanA, fixture.vaultKeylet, "loan A created");

        // 3. Installments 1 to 11, each paid before its due date. The eleventh is all fee.
        for (std::uint32_t instalment = 1; instalment <= kFeeOnlyInstalment; ++instalment)
        {
            env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
            payAndCheck(
                env,
                fixture,
                asset,
                fixture.depositor,
                loanA,
                0,
                instalment == kFeeOnlyInstalment,
                "instalment " + std::to_string(instalment));
        }

        // 4. The late payment of the final instalment repays the last 1 of principal as usual.
        env.close(nextDueDate(env, loanA) + NetClock::duration{1});
        payAndCheck(
            env,
            fixture,
            asset,
            fixture.depositor,
            loanA,
            tfLoanLatePayment,
            false,
            "the late payment");
    }

    // Without fixLendingProtocolV1_2 the schedule is rounded as in 3.5.0: installments 1 to 8 each
    // credit the vault 1 and instalment 9 is all management fee. LoanPay rejects it with
    // tecPRECISION_LOSS, on time or late, as in 3.5.0, and the Loan is unchanged.
    void
    testFeeOnlyInstalmentWithoutFix()
    {
        testcase(
            "Without fixLendingProtocolV1_2, an instalment that is all management fee is rejected");

        using namespace test::jtx;
        Env env{*this, fixedPrecisionAsIn350(all_ | featureLendingProtocolV1_1)};
        auto const accounts = setupAccounts(env, AssetKind::Iou);
        auto const& asset = accounts.asset;
        auto const fixture = setupFixture(env, accounts);
        BEAST_EXPECT(getVaultVersion(env.le(fixture.vaultKeylet)) == VaultVersion::FixedPrecision);
        Keylet const loanA = openLoanA(env, fixture);
        logLoan(env, loanA, fixture.vaultKeylet, "loan A created without the fix");

        for (std::uint32_t instalment = 1; instalment < kFeeOnlyInstalmentWithoutFix; ++instalment)
        {
            env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
            payAndCheck(
                env,
                fixture,
                asset,
                fixture.depositor,
                loanA,
                0,
                false,
                "instalment " + std::to_string(instalment) + " without the fix");
        }

        auto const before = snapshot(env, fixture, asset, loanA);
        BEAST_EXPECT(before.paymentRemaining == kPaymentTotal - kFeeOnlyInstalmentWithoutFix + 1);
        BEAST_EXPECT(before.totalValue == 4);
        BEAST_EXPECT(before.managementFee == 1);

        env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
        TER const onTime = payInstalment(env, fixture.depositor, asset, loanA);
        BEAST_EXPECTS(onTime == tecPRECISION_LOSS, "instalment 9 returned " + transToken(onTime));

        env.close(nextDueDate(env, loanA) + NetClock::duration{1});
        TER const late = payInstalment(env, fixture.depositor, asset, loanA, tfLoanLatePayment);
        BEAST_EXPECTS(late == tecPRECISION_LOSS, "late instalment 9 returned " + transToken(late));

        auto const after = snapshot(env, fixture, asset, loanA);
        BEAST_EXPECT(after.paymentRemaining == before.paymentRemaining);
        BEAST_EXPECT(after.totalValue == before.totalValue);
        BEAST_EXPECT(after.managementFee == before.managementFee);
        BEAST_EXPECT(after.available == before.available);
        BEAST_EXPECT(after.owner == before.owner);
    }

    // The all-fee instalment paid late. With LateInterestRate 0 the late payment owes no late
    // interest, so the vault part is still 0. (With late interest it is no longer 0.)
    void
    testFeeOnlyInstalmentPaidLate()
    {
        testcase("An instalment that is all management fee can be paid late");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, AssetKind::Iou);
        auto const fixture = setupFixture(env, accounts);
        Keylet const loanA = openLoanA(env, fixture);
        payToFeeOnlyInstalment(env, fixture, fixture.depositor, accounts.asset, loanA);

        env.close(nextDueDate(env, loanA) + NetClock::duration{1});
        payAndCheck(
            env,
            fixture,
            accounts.asset,
            fixture.depositor,
            loanA,
            tfLoanLatePayment,
            true,
            "late instalment 11");
    }

    void
    testFeeOnlyInstalmentMpt()
    {
        testcase("An instalment that is all management fee can be paid with an MPT");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, AssetKind::Mpt);
        // An MPT vault takes no Scale.
        auto const fixture = setupFixture(env, accounts, std::nullopt);
        Keylet const loanA = openLoanA(env, fixture);
        payToFeeOnlyInstalment(env, fixture, fixture.depositor, accounts.asset, loanA);

        env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
        payAndCheck(
            env, fixture, accounts.asset, fixture.depositor, loanA, 0, true, "MPT instalment 11");
    }

    // The broker owner is deep frozen, so it cannot receive the fee: it goes into
    // CoverAvailable instead.
    void
    testFeeOnlyInstalmentIntoCover()
    {
        testcase("An instalment that is all management fee can be paid into cover");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, AssetKind::Iou);
        auto const fixture = setupFixture(env, accounts);
        Keylet const loanA = openLoanA(env, fixture);
        payToFeeOnlyInstalment(env, fixture, fixture.depositor, accounts.asset, loanA);

        env(trust(
            accounts.issuer, accounts.asset(0), accounts.owner, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
        payAndCheck(
            env,
            fixture,
            accounts.asset,
            fixture.depositor,
            loanA,
            0,
            true,
            "instalment 11 into cover",
            FeeTo::Cover);
    }

    // The broker owner is deep frozen, so loan A's fee-only eleventh instalment pays its fee into
    // CoverAvailable. LoanBrokerCoverDeposit stops at the Open limit (9e15 at Scale 0), but a fee
    // redirected into cover is not capped: loan B's service fee of 1e15 takes CoverAvailable from
    // 9e15 to 1e16, where the cover grid is 10. Loan A's fee of 1 then floors to 0 and is
    // forgiven: the instalment is paid and nothing moves. Fee-only instalments only exist with
    // fixLendingProtocolV1_2, so there is no leg without it.
    void
    testFeeOnlyInstalmentIntoCoarsenedCover(FeatureBitset features)
    {
        testcase("An instalment that is all management fee is forgiven past the Open limit");

        using namespace test::jtx;
        using namespace loan;
        Env env{*this, features};

        Number const openLimit{9, 15};
        Number const bigFee{1, 15};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{1, 16},
                .ownerTrust = openLimit,
                .depositorFunds = Number{3, 15},
                .ownerFunds = openLimit,
            });
        auto const& asset = accounts.asset;
        auto const fixture = setupFixture(env, accounts);

        env(loan_broker::coverDeposit(accounts.owner, fixture.brokerKeylet.key, asset(openLimit)));
        env.close();

        Keylet const loanA = openLoanA(env, fixture);

        // Loan B charges no interest, so its service fee is its only fee.
        auto const brokerSle = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        Keylet const loanB = keylet::loan(
            fixture.brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(set(fixture.depositor, fixture.brokerKeylet.key, Number{1'000}),
            kLoanServiceFee(bigFee),
            loan::kGracePeriod(kGracePeriod),
            loan::kPaymentInterval(kPaymentInterval),
            loan::kPaymentTotal(kPaymentTotal),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        if (!BEAST_EXPECT(env.le(loanB)))
            return;

        env(trust(
            accounts.issuer, accounts.asset(0), accounts.owner, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        env.close(nextDueDate(env, loanA) - (2 * kSecondsBeforeDue));
        BEAST_EXPECT(
            submitAndClose(env, pay(fixture.depositor, loanB.key, asset(bigFee + 1'000).value())) ==
            tesSUCCESS);
        BEAST_EXPECT(snapshot(env, fixture, asset, loanA).cover == Number(1, 16));

        // Loan A's installments before the fee-only one credit the vault and pay no fee.
        payToFeeOnlyInstalment(env, fixture, fixture.depositor, asset, loanA);
        BEAST_EXPECT(snapshot(env, fixture, asset, loanA).cover == Number(1, 16));

        env.close(nextDueDate(env, loanA) - kSecondsBeforeDue);
        auto const before = snapshot(env, fixture, asset, loanA);
        auto const borrowerBefore = env.balance(fixture.depositor, asset);
        auto const dueBefore = nextDueDate(env, loanA);
        TER const result = payInstalment(env, fixture.depositor, asset, loanA);
        logLoan(env, loanA, fixture.vaultKeylet, "instalment 11 returned " + transToken(result));
        auto const after = snapshot(env, fixture, asset, loanA);

        // Every instalment advances the schedule by one unit, and none moves the cover or the
        // owner's balance.
        BEAST_EXPECTS(result == tesSUCCESS, transToken(result));
        BEAST_EXPECT(before.paymentRemaining - after.paymentRemaining == 1);
        BEAST_EXPECT(before.totalValue - after.totalValue == 1);
        BEAST_EXPECT(nextDueDate(env, loanA) > dueBefore);
        BEAST_EXPECT(after.cover == before.cover);
        BEAST_EXPECT(after.owner == before.owner);
        // The fee is forgiven: the borrower pays nothing and the vault side is untouched.
        BEAST_EXPECT(before.managementFee - after.managementFee == 1);
        BEAST_EXPECT(env.balance(fixture.depositor, asset) == borrowerBefore);
        BEAST_EXPECT(after.available == before.available);
        BEAST_EXPECT(after.deployed == before.deployed);
        BEAST_EXPECT(after.yield == before.yield);
        BEAST_EXPECT(after.debtTotal == before.debtTotal);
    }

    // The broker owner borrows from its own broker. The fee would go from the owner to itself, so
    // nothing moves, but the instalment is still paid.
    void
    testFeeOnlyInstalmentOwnerBorrower()
    {
        testcase("An instalment that is all management fee can be paid by the broker owner");

        using namespace test::jtx;
        using namespace loan;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, AssetKind::Iou);
        auto const fixture = setupFixture(env, accounts);

        Keylet const loanKeylet = openLoanA(env, fixture, fixture.owner);
        if (!BEAST_EXPECT(env.le(loanKeylet)))
            return;
        payToFeeOnlyInstalment(env, fixture, fixture.owner, accounts.asset, loanKeylet);

        env.close(nextDueDate(env, loanKeylet) - kSecondsBeforeDue);
        payAndCheck(
            env,
            fixture,
            accounts.asset,
            fixture.owner,
            loanKeylet,
            0,
            true,
            "owner instalment 11",
            FeeTo::Self);
    }

    // Loan A is impaired two instalments behind, at its fee-only eleventh instalment. Paying it
    // late gives the vault nothing and leaves the final instalment overdue. The loan stays
    // impaired and the paper loss stays at the whole principal left, 1.
    void
    testFeeOnlyLateInstalmentKeepsLoanImpaired(AssetKind kind, bool ownerBorrows)
    {
        testcase(
            std::string{"A late instalment that is all management fee keeps a late loan "
                        "impaired, borrowed by the "} +
            (ownerBorrows ? "broker owner" : "depositor") + ", " + getAssetKindName(kind));

        using namespace test::jtx;
        using namespace loan;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, kind);
        auto const fixture = setupFixture(env, accounts, kind);
        auto const [borrower, loanKeylet] =
            setupImpairedLoanA(env, fixture, accounts.asset, ownerBorrows, 2);

        env(pay(borrower, loanKeylet.key, accounts.asset(Number{1}).value(), tfLoanLatePayment));
        env.close();

        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanSle && vaultSle))
            return;
        BEAST_EXPECT(loanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == kPaymentTotal - kFeeOnlyInstalment);
        BEAST_EXPECT(Number{loanSle->at(sfPrincipalOutstanding)} == Number{1});
        BEAST_EXPECT(Number{loanSle->at(sfManagementFeeOutstanding)} == Number{0});
        BEAST_EXPECT(Number{vaultSle->at(sfLossUnrealized)} == Number{1});
        checkVaultLoanSums(env, fixture, {loanKeylet});
    }

    // Loan A is impaired one instalment behind, at its fee-only eleventh instalment. Paying it
    // late gives the vault nothing, because it is all management fee, but it brings the loan up
    // to date. The loan is unimpaired and the whole paper loss is cleared.
    void
    testFeeOnlyLateInstalmentUnimpairsLoan(AssetKind kind, bool ownerBorrows)
    {
        testcase(
            std::string{"A late instalment that is all management fee unimpairs a loan it "
                        "brings up to date, borrowed by the "} +
            (ownerBorrows ? "broker owner" : "depositor") + ", " + getAssetKindName(kind));

        using namespace test::jtx;
        using namespace loan;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const accounts = setupAccounts(env, kind);
        auto const fixture = setupFixture(env, accounts, kind);
        auto const [borrower, loanKeylet] =
            setupImpairedLoanA(env, fixture, accounts.asset, ownerBorrows, 1);

        env(pay(borrower, loanKeylet.key, accounts.asset(Number{1}).value(), tfLoanLatePayment));
        env.close();

        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanSle && vaultSle))
            return;
        BEAST_EXPECT(!loanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == kPaymentTotal - kFeeOnlyInstalment);
        BEAST_EXPECT(Number{loanSle->at(sfPrincipalOutstanding)} == Number{1});
        BEAST_EXPECT(Number{loanSle->at(sfManagementFeeOutstanding)} == Number{0});
        BEAST_EXPECT(Number{vaultSle->at(sfLossUnrealized)} == Number{0});
        checkVaultLoanSums(env, fixture, {loanKeylet});
    }

public:
    void
    run() override
    {
        testFeeOnlyInstalment();
        testFeeOnlyInstalmentPaidLate();
        testFeeOnlyInstalmentWithoutFix();
        testFeeOnlyInstalmentMpt();
        testFeeOnlyInstalmentIntoCover();
        testFeeOnlyInstalmentOwnerBorrower();
        for (AssetKind const kind : kAssetKinds)
        {
            for (bool const ownerBorrows : {false, true})
            {
                testFeeOnlyLateInstalmentKeepsLoanImpaired(kind, ownerBorrows);
                testFeeOnlyLateInstalmentUnimpairsLoan(kind, ownerBorrows);
            }
        }
        auto const fixedPrecision = all_ | featureLendingProtocolV1_1;
        testFeeOnlyInstalmentIntoCoarsenedCover(fixedPrecision);
    }
};

BEAST_DEFINE_TESTSUITE(LoanPayFeeOnlyInstalment, app, xrpl);

}  // namespace xrpl
