#pragma once

#include <test/app/lending/LoanTestBase.h>
#include <test/app/vault/VaultFixedPrecisionBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xrpl {

// Shared scaffolding for the lending FixedPrecision test suites: closed-ended lending vault and
// loan fixtures on top of the vault-only VaultFixedPrecisionBase. Keep this header to what a
// suite needs when it does not coarsen a vault. The coarsened-vault fixture lives in
// LoanPayFixedPrecisionBase and the LoanManage-only helpers in LoanManageFixedPrecisionBase.
class LoanFixedPrecisionBase : public VaultFixedPrecisionBase
{
protected:
    enum class AssetKind { Iou, Mpt, Xrp };

    static constexpr std::array kAssetKinds{AssetKind::Iou, AssetKind::Mpt, AssetKind::Xrp};

    static std::string
    getAssetKindName(AssetKind kind)
    {
        switch (kind)
        {
            case AssetKind::Iou:
                return "IOU";
            case AssetKind::Mpt:
                return "MPT";
            case AssetKind::Xrp:
                return "XRP";
        }
        return "unknown";  // LCOV_EXCL_LINE
    }

    struct AssetAccountsParams
    {
        // Lets the issuer of an IOU or an MPT claw it back.
        bool clawback = false;
        // What the depositor gets of an IOU or an MPT.
        std::uint64_t depositorFunds = 100'000;
        // The XRP the owner and the depositor each get when the vault holds XRP.
        std::uint32_t xrpFunds = 1'000'000;
    };

    // Funds an owner and a depositor for a lending vault that holds an asset of the given kind.
    // For an IOU or an MPT both get 1,000,000 XRP and the depositor gets depositorFunds of the
    // asset. For XRP both get xrpFunds.
    static AssetAccounts
    setupAssetAccounts(test::jtx::Env& env, AssetKind kind, AssetAccountsParams const& params)
    {
        using namespace test::jtx;

        switch (kind)
        {
            case AssetKind::Iou:
                return setupIou(
                    env,
                    {
                        .clawback = params.clawback,
                        .depositorTrust = Number{static_cast<std::int64_t>(params.depositorFunds)},
                    });
            case AssetKind::Mpt:
                return setupMpt(
                    env,
                    {
                        .maxAmt = params.depositorFunds,
                        .withDepositor = true,
                        .holderFunds = params.depositorFunds,
                        .clawback = params.clawback,
                    });
            case AssetKind::Xrp:
                break;
        }
        AssetAccounts accounts;
        accounts.asset = xrpIssue();
        env.fund(XRP(params.xrpFunds), accounts.owner, accounts.depositor);
        env.close();
        return accounts;
    }

    static AssetAccounts
    setupAssetAccounts(test::jtx::Env& env, AssetKind kind)
    {
        return setupAssetAccounts(env, kind, AssetAccountsParams{});
    }

    // Funds holder and gives it a USD trust line with the given balance.
    static void
    fundIouHolder(
        test::jtx::Env& env,
        test::jtx::Account const& holder,
        AssetAccounts const& accounts,
        Number const& trustLimit,
        Number const& funds)
    {
        using namespace test::jtx;

        env.fund(XRP(1'000'000), holder);
        env.close();
        env(trust(holder, accounts.asset(trustLimit)));
        env.close();
        env(pay(accounts.issuer, holder, accounts.asset(funds)));
        env.close();
    }

    // A closed-ended vault (required by LoanBrokerSet) with a deposit booked,
    // advanced into the Investment phase, with a LoanBroker attached. The vault
    // version follows the amendments active in env. redemptionDate is when
    // VaultWithdraw becomes possible; tests that withdraw must advance past it.
    // Vault holds an Env&, so the struct is aggregate-initialized by
    // setupLendingVault.
    struct LendingFixture
    {
        test::jtx::Vault vault;
        Keylet vaultKeylet;
        Keylet brokerKeylet;
        NetClock::time_point redemptionDate;
        // The broker owner (loan counterparty) and the depositor, who borrows in
        // openLoan.
        test::jtx::Account owner;
        test::jtx::Account depositor;
    };

    // Cover rates default to 0%, so no cover deposit is needed; pass non-zero
    // values to exercise First-Loss Capital. scale overrides the default sfScale.
    // managementFeeRate defaults to 0%, so interest due equals gross interest.
    static LendingFixture
    setupLendingVault(
        test::jtx::Env& env,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        PrettyAsset const& asset,
        Number const& depositAmount,
        std::chrono::seconds investmentWindow = std::chrono::seconds{1'000'000},
        std::optional<std::uint8_t> scale = std::nullopt,
        TenthBips32 coverRateMinimum = TenthBips32(0),
        TenthBips32 coverRateLiquidation = TenthBips32(0),
        TenthBips16 managementFeeRate = TenthBips16(0))
    {
        using namespace test::jtx;
        using namespace loan_broker;

        Vault const vault{env};
        auto [tx, vaultKeylet, subscriptionDate] = vault.createClosedEnded({
            .owner = owner,
            .asset = asset,
            .subscriptionOffset = std::chrono::seconds{60},
            .investmentWindow = investmentWindow,
        });
        if (scale)
            tx[sfScale] = *scale;
        env(tx);
        env.close();

        env(vault.deposit(
            {.depositor = depositor, .id = vaultKeylet.key, .amount = asset(depositAmount)}));
        env.close();

        vault.closePastSubscription(subscriptionDate);

        auto const brokerKeylet =
            keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        env(set(owner, vaultKeylet.key),
            kCoverRateMinimum(coverRateMinimum),
            kCoverRateLiquidation(coverRateLiquidation),
            kManagementFeeRate(managementFeeRate));
        env.close();

        return {
            .vault = vault,
            .vaultKeylet = vaultKeylet,
            .brokerKeylet = brokerKeylet,
            .redemptionDate = subscriptionDate + investmentWindow,
            .owner = owner,
            .depositor = depositor,
        };
    }

    // The keylet of the next Loan the fixture's broker originates.
    static Keylet
    nextLoanKeylet(test::jtx::Env& env, LendingFixture const& fixture)
    {
        auto const brokerSle = env.le(fixture.brokerKeylet);
        return keylet::loan(
            fixture.brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
    }

    // The terms of the LoanSet that openLoan submits, other than principal and PaymentTotal.
    struct OpenLoanParams
    {
        TenthBips32 interestRate = TenthBips32(0);
        // Passed through to LoanSet, e.g. tfLoanOverpayment.
        std::uint32_t flags = 0;
        std::uint32_t paymentInterval = 120;
        std::uint32_t gracePeriod = 60;
        // Defaults to fixture.depositor.
        std::optional<test::jtx::Account> borrower = std::nullopt;
        // The LoanSet carries each of these two fields only when it is given.
        std::optional<TenthBips32> lateInterestRate = std::nullopt;
        std::optional<Number> latePaymentFee = std::nullopt;
    };

    // Submits a LoanSet for principal against the fixture's broker, countersigned by
    // fixture.owner, and returns the keylet of the new loan.
    static Keylet
    openLoan(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        Number const& principal,
        std::uint32_t paymentTotal,
        OpenLoanParams const& params)
    {
        using namespace test::jtx;
        using namespace loan;

        auto const setLateTerms = [&params](Env& txEnv, JTx& jt) {
            if (params.lateInterestRate)
                std::invoke(kLateInterestRate(*params.lateInterestRate), txEnv, jt);
            if (params.latePaymentFee)
                std::invoke(kLatePaymentFee(*params.latePaymentFee), txEnv, jt);
        };

        auto const loanKeylet = nextLoanKeylet(env, fixture);
        env(set(params.borrower.value_or(fixture.depositor),
                fixture.brokerKeylet.key,
                principal,
                params.flags),
            kInterestRate(params.interestRate),
            setLateTerms,
            kGracePeriod(params.gracePeriod),
            kPaymentInterval(params.paymentInterval),
            kPaymentTotal(paymentTotal),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        return loanKeylet;
    }

    static Keylet
    openLoan(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        Number const& principal,
        std::uint32_t paymentTotal)
    {
        return openLoan(env, fixture, principal, paymentTotal, OpenLoanParams{});
    }

    // Has the broker owner impair the loans once they have missed missedDueDates more due dates.
    // The ledger closes half a payment interval after the last of those due dates. The clock
    // follows the last loan, and a loan opened a few seconds before it has missed as many.
    static void
    impairAfterMissedDueDates(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        std::vector<Keylet> const& loanKeylets,
        std::uint32_t missedDueDates)
    {
        auto const loanSle = env.le(loanKeylets.back());
        std::uint32_t const nextDueDate = loanSle->at(sfNextPaymentDueDate);
        std::uint32_t const interval = loanSle->at(sfPaymentInterval);
        std::uint32_t const lateTime =
            nextDueDate + ((missedDueDates - 1) * interval) + (interval / 2);
        env.close(NetClock::time_point{NetClock::duration{lateTime}});

        for (Keylet const& loanKeylet : loanKeylets)
            env(test::jtx::loan::manage(fixture.owner, loanKeylet.key, tfLoanImpair));
        env.close();
    }

    // Fails the test unless the fixture's vault is FixedPrecision. checkVaultLoanSums checks
    // nothing on any other vault type, so a suite calls this where it builds its fixture.
    void
    expectFixedPrecisionVault(test::jtx::Env& env, LendingFixture const& fixture)
    {
        auto const vaultSle = env.le(fixture.vaultKeylet);
        BEAST_EXPECT(vaultSle && getVaultVersion(vaultSle) == VaultVersion::FixedPrecision);
    }

    // Forwards to the shared checkFixedPrecisionVaultAssetsDeployed
    // (LoanTestBase.h): AssetsDeployed against broker and loan sums, stored against
    // derived AssetsTotal, and AssetsAvailable against the pseudo-account balance.
    void
    checkVaultLoanSums(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        std::vector<Keylet> const& loanKeylets,
        std::string const& label = {})
    {
        test::checkFixedPrecisionVaultAssetsDeployed(
            *this, env, fixture.vaultKeylet, {fixture.brokerKeylet}, loanKeylets, label);
    }
};

}  // namespace xrpl
