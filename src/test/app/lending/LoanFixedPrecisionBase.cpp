#include <test/app/lending/LoanFixedPrecisionBase.h>

#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/ter.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <cstdint>
#include <tuple>
#include <vector>

namespace xrpl {

LoanFixedPrecisionBase::AssetAccounts
LoanFixedPrecisionBase::setupAssetAccounts(
    test::jtx::Env& env,
    AssetKind kind,
    AssetAccountsParams const& params)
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

Keylet
LoanFixedPrecisionBase::nextLoanKeylet(test::jtx::Env& env, LendingFixture const& fixture)
{
    auto const brokerSle = env.le(fixture.brokerKeylet);
    return keylet::loan(
        fixture.brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
}

TER
LoanFixedPrecisionBase::submitAndClose(test::jtx::Env& env, json::Value const& tx)
{
    env(tx, test::jtx::Ter(std::ignore));
    TER const result = env.ter();
    env.close();
    return result;
}

void
LoanFixedPrecisionBase::impairAfterMissedDueDates(
    test::jtx::Env& env,
    LendingFixture const& fixture,
    std::vector<Keylet> const& loanKeylets,
    std::uint32_t missedDueDates)
{
    auto const loanSle = env.le(loanKeylets.back());
    std::uint32_t const nextDueDate = loanSle->at(sfNextPaymentDueDate);
    std::uint32_t const interval = loanSle->at(sfPaymentInterval);
    std::uint32_t const lateTime = nextDueDate + ((missedDueDates - 1) * interval) + (interval / 2);
    env.close(NetClock::time_point{NetClock::duration{lateTime}});

    for (Keylet const& loanKeylet : loanKeylets)
        env(test::jtx::loan::manage(fixture.owner, loanKeylet.key, tfLoanImpair));
    env.close();
}

}  // namespace xrpl
