#include <xrpl/ledger/entries/AccountRootEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OwnerCounts.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SponsorshipEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <limits>

namespace xrpl {

template <typename ViewT>
XRPAmount
AccountRootEntry<ViewT>::reserve(ReserveAdjustment adj) const
{
    auto const& view = this->readView();
    auto const j = this->journal();

    XRPL_ASSERT(this->exists(), "xrpl::AccountRootEntry::reserve : entry exists");

    if (!view.rules().enabled(featureSponsor))
    {
        XRPL_ASSERT(
            adj.accountCountDelta == 0, "xrpl::AccountRootEntry::reserve : no account count delta");
        return view.fees().accountReserve(this->sleRef().at(sfOwnerCount) + adj.ownerCountDelta, 1);
    }
    std::uint32_t const currentOwnerCount = ownerCount(adj.ownerCountDelta);
    std::uint32_t const currentAccountCount =
        detail::accountCountImpl(*this, adj.accountCountDelta, j);

    return view.fees().accountReserve(currentOwnerCount, currentAccountCount);
}

template <typename ViewT>
std::uint32_t
AccountRootEntry<ViewT>::ownerCount(std::int32_t ownerCountAdj) const
{
    auto const j = this->journal();

    XRPL_ASSERT(this->exists(), "xrpl::AccountRootEntry::ownerCount : entry exists");

    AccountID const id = this->sleRef().at(sfAccount);
    std::uint32_t const currentOwnerCount = this->sleRef().at(sfOwnerCount);
    std::uint32_t const sponsoredOwnerCount = this->sleRef().at(sfSponsoredOwnerCount);
    std::uint32_t const sponsoringOwnerCount = this->sleRef().at(sfSponsoringOwnerCount);

    XRPL_ASSERT(
        currentOwnerCount >= sponsoredOwnerCount,
        "xrpl::AccountRootEntry::ownerCount : OwnerCount must be greater than or equal to "
        "SponsoredOwnerCount");

    std::int64_t deltaCount =
        static_cast<std::int64_t>(ownerCountAdj) - sponsoredOwnerCount + sponsoringOwnerCount;

    if (deltaCount > std::numeric_limits<std::int32_t>::max())
    {
        // LCOV_EXCL_START
        deltaCount = std::numeric_limits<std::int32_t>::max();
        JLOG(j.fatal()) << "Account " << id << " delta count exceeds max, "
                        << "adjustment: " << ownerCountAdj
                        << ", sponsoredCount: " << sponsoredOwnerCount
                        << ", sponsoringOwnerCount: " << sponsoringOwnerCount;
        // LCOV_EXCL_STOP
    }
    else if (deltaCount < std::numeric_limits<std::int32_t>::min())
    {
        // LCOV_EXCL_START
        deltaCount = std::numeric_limits<std::int32_t>::min();
        JLOG(j.fatal()) << "Account " << id << " delta count is below min, "
                        << "adjustment: " << ownerCountAdj
                        << ", sponsoredCount: " << sponsoredOwnerCount
                        << ", sponsoringCount: " << sponsoringOwnerCount;
        // LCOV_EXCL_STOP
    }

    return detail::confineOwnerCount(currentOwnerCount, deltaCount);
}

template <typename ViewT>
TER
AccountRootEntry<ViewT>::checkReserve(
    ApplyViewContext ctx,
    XRPAmount accBalance,
    AccountRootEntry<ApplyView> const* sponsor,
    ReserveAdjustment adj,
    TER insufReserveCode) const
{
    if (!this->exists())
        return tefINTERNAL;  // LCOV_EXCL_LINE
    XRPL_ASSERT(
        &ctx.view == &this->readView(),
        "xrpl::AccountRootEntry::checkReserve : context view is the view of the entry");
    XRPL_ASSERT(
        !isTesSuccess(insufReserveCode),
        "xrpl::AccountRootEntry::checkReserve : insufReserveCode is not tesSUCCESS");
    if (ctx.view.rules().enabled(featureSponsor))
    {
        if (sponsor != nullptr)
        {
            XRPL_ASSERT(
                &ctx.view == &sponsor->readView(),
                "xrpl::AccountRootEntry::checkReserve : context view is the view of the sponsor");
            SponsorshipEntryR const sle(
                (*sponsor)->at(sfAccount), this->sleRef().at(sfAccount), ctx.view, this->journal());

            // A reserve-sponsored tx must carry a sponsor signature
            // (cosigning path) and/or have a pre-existing sponsorship SLE
            // (prefunded path). Absence of both is an internal invariant break.
            if (isReserveSponsored(ctx.tx) && !sle && !ctx.tx.isFieldPresent(sfSponsorSignature))
            {
                // LCOV_EXCL_START
                UNREACHABLE(
                    "xrpl::AccountRootEntry::checkReserve : reserve-sponsored tx has neither a "
                    "sponsor signature nor a sponsorship object");
                return tecINTERNAL;
                // LCOV_EXCL_STOP
            }

            if (sle)
            {
                auto const ownerCountAllowed = sle->at(sfRemainingOwnerCount);
                if (adj.ownerCountDelta > 0 &&
                    ownerCountAllowed < static_cast<std::uint32_t>(adj.ownerCountDelta))
                    return insufReserveCode;
            }

            auto const sponsorBalance = (*sponsor)->at(sfBalance).xrp();
            XRPAmount const sponsorReserve = sponsor->reserve(adj);

            if (sponsorBalance < sponsorReserve)
                return insufReserveCode;
        }
        else
        {
            XRPAmount const reserve = this->reserve(adj);
            if (accBalance < reserve)
                return insufReserveCode;
        }
    }
    else
    {
        XRPL_ASSERT(
            sponsor == nullptr,
            "xrpl::AccountRootEntry::checkReserve : featureSponsor disabled and sponsor not "
            "provided");
        XRPL_ASSERT(
            adj.accountCountDelta == 0,
            "xrpl::AccountRootEntry::checkReserve : accountCountDelta is 0");
        if (accBalance < this->reserve(adj))
            return insufReserveCode;
    }
    return tesSUCCESS;
}

template <typename ViewT>
TER
AccountRootEntry<ViewT>::checkReserve(
    ApplyViewContext ctx,
    XRPAmount accBalance,
    ReserveAdjustment adj) const
{
    auto sponsorExp = getEffectiveTxReserveSponsor(ctx, *this);
    if (!sponsorExp)
        return sponsorExp.error();  // LCOV_EXCL_LINE

    return checkReserve(ctx, accBalance, sponsorPtr(*sponsorExp), adj);
}

template <typename ViewT>
XRPAmount
AccountRootEntry<ViewT>::xrpLiquid(std::int32_t ownerCountAdj) const
{
    if (!this->exists())
        return beast::kZero;

    auto const& view = this->readView();
    auto const j = this->journal();
    AccountID const id = this->sleRef().at(sfAccount);

    // Return the balance minus the reserve.
    std::uint32_t const currentOwnerCount = detail::confineOwnerCount(
        view.ownerCountHook(id, OwnerCounts(this->rawSle())).count(), ownerCountAdj);
    std::uint32_t const currentAccountCount = detail::accountCountImpl(*this, 0, j);

    // Pseudo-accounts have no reserve requirement.
    auto const reserve = isPseudoAccount()
        ? XRPAmount{0}
        : view.fees().accountReserve(currentOwnerCount, currentAccountCount);

    STAmount const fullBalance = this->sleRef().at(sfBalance);

    auto const balance = view.balanceHookIOU(id, xrpAccount(), fullBalance);

    STAmount const amount = (balance < reserve) ? STAmount{0} : balance - reserve;

    JLOG(j.trace()) << "AccountRootEntry::xrpLiquid:" << " account=" << to_string(id)
                    << " amount=" << amount.getFullText()
                    << " fullBalance=" << fullBalance.getFullText()
                    << " balance=" << balance.getFullText() << " reserve=" << reserve
                    << " ownerCount=" << currentOwnerCount << " ownerCountAdj=" << ownerCountAdj;

    return amount.xrp();
}

template <typename ViewT>
bool
AccountRootEntry<ViewT>::isPseudoAccount() const
{
    return this->exists() && isPseudoAccountSle(this->rawSle());
}

template <typename ViewT>
void
AccountRootEntry<ViewT>::adjustOwnerCountSigned(
    AccountRootEntry<ApplyView>* sponsor,
    std::int32_t adjustment)
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();

    if (view.rules().enabled(featureSponsor))
    {
        XRPL_ASSERT(
            this->exists(), "xrpl::AccountRootEntry::adjustOwnerCountSigned : valid account sle");
        if (!this->exists())
            return;  // LCOV_EXCL_LINE

        AccountID const accountID = this->sleRef().at(sfAccount);

        XRPL_ASSERT(
            adjustment,
            "xrpl::AccountRootEntry::adjustOwnerCountSigned : nonzero adjustment input");

        OwnerCounts const currentOwnerCount(this->rawSle());
        OwnerCounts totalOwnerCount(currentOwnerCount);

        if (sponsor != nullptr)
        {
            XRPL_ASSERT(
                &sponsor->applyView() == &view,
                "xrpl::AccountRootEntry::adjustOwnerCountSigned : sponsor is over the view of the "
                "entry");
            AccountRootEntry<ApplyView>& sponsorRef = *sponsor;
            AccountID const sponsorID = sponsorRef->at(sfAccount);

            totalOwnerCount.sponsored = detail::adjustOwnerCountImpl(
                view, this->mutableRawSle(), sfSponsoredOwnerCount, accountID, adjustment, j);

            {
                OwnerCounts const sponsorCurrent(sponsorRef.rawSle());
                OwnerCounts sponsorAdjustment(sponsorCurrent);
                sponsorAdjustment.sponsoring = detail::adjustOwnerCountImpl(
                    view,
                    sponsorRef.mutableRawSle(),
                    sfSponsoringOwnerCount,
                    sponsorID,
                    adjustment,
                    j);
                view.adjustOwnerCountHook(sponsorID, sponsorCurrent, sponsorAdjustment);
            }

            SponsorshipEntryW sponsorship(sponsorID, accountID, view, j);
            if (sponsorship && adjustment > 0)
            {
                // Only decrease the pre-funded ReserveCount on Sponsorship if we assign new
                // objects. Removing/reassigning ownership of the object doesn't increase
                // RemainingOwnerCount back. Don't call hook because this counter is not something
                // that requires reserve (like other sf...OwnerCounts do).
                detail::adjustOwnerCountImpl(
                    view,
                    sponsorship.mutableRawSle(),
                    sfRemainingOwnerCount,
                    sponsorID,
                    -adjustment,
                    j);
            }
        }

        totalOwnerCount.owner = detail::adjustOwnerCountImpl(
            view, this->mutableRawSle(), sfOwnerCount, accountID, adjustment, j);
        view.adjustOwnerCountHook(accountID, currentOwnerCount, totalOwnerCount);
    }
    else
    {
        XRPL_ASSERT(
            this->exists(),
            "xrpl::AccountRootEntry::adjustOwnerCountSigned : valid account sle without Sponsor");
        if (!this->exists())
            return;
        // The remaining checks are only asserts, to preserve the existing behavior.
        XRPL_ASSERT(
            sponsor == nullptr,
            "xrpl::AccountRootEntry::adjustOwnerCountSigned : sponsor not enabled");
        XRPL_ASSERT(
            adjustment,
            "xrpl::AccountRootEntry::adjustOwnerCountSigned : nonzero adjustment input without "
            "Sponsor");
        std::uint32_t const current{this->sleRef().at(sfOwnerCount)};
        AccountID const id = this->sleRef().at(sfAccount);
        std::uint32_t const adjusted = detail::confineOwnerCount(current, adjustment, id, j);

        OwnerCounts const currentOwnerCount(this->rawSle());
        OwnerCounts finalOwnerCount(currentOwnerCount);
        finalOwnerCount.owner = adjusted;

        view.adjustOwnerCountHook(id, currentOwnerCount, finalOwnerCount);
        this->sleRef().at(sfOwnerCount) = adjusted;
        this->updateInView();
    }
}

template <typename ViewT>
void
AccountRootEntry<ViewT>::increaseOwnerCount(
    std::uint32_t count,
    AccountRootEntry<ApplyView>* sponsor)
    requires Base::kIsWritable
{
    XRPL_ASSERT(
        count != 0 && count <= std::numeric_limits<std::int32_t>::max(),
        "xrpl::AccountRootEntry::increaseOwnerCount : count in signed delta range");
    if (count == 0 || count > std::numeric_limits<std::int32_t>::max())
        return;  // LCOV_EXCL_LINE

    adjustOwnerCountSigned(sponsor, unsafeCast<std::int32_t>(count));
}

template <typename ViewT>
void
AccountRootEntry<ViewT>::increaseOwnerCount(ApplyViewContext ctx, std::uint32_t count)
    requires Base::kIsWritable
{
    XRPL_ASSERT(
        &ctx.view == &this->applyView(),
        "xrpl::AccountRootEntry::increaseOwnerCount : context view is the view of the entry");
    if (!this->exists())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::AccountRootEntry::increaseOwnerCount : entry exists");
        return;
        // LCOV_EXCL_STOP
    }

    auto sponsorExp = getEffectiveTxReserveSponsor(ctx, *this);

    // The sponsor's existence is validated by checkReserve/checkSponsor before
    // any owner-count mutation, so loading it here cannot fail.
    XRPL_ASSERT(
        sponsorExp.has_value(),
        "xrpl::AccountRootEntry::increaseOwnerCount : sponsor validated before mutation");

    increaseOwnerCount(count, sponsorExp ? sponsorPtr(*sponsorExp) : nullptr);
}

template <typename ViewT>
void
AccountRootEntry<ViewT>::decreaseOwnerCount(
    std::uint32_t count,
    AccountRootEntry<ApplyView>* sponsor)
    requires Base::kIsWritable
{
    XRPL_ASSERT(
        count != 0 && count <= std::numeric_limits<std::int32_t>::max(),
        "xrpl::AccountRootEntry::decreaseOwnerCount : count in signed delta range");
    if (count == 0 || count > std::numeric_limits<std::int32_t>::max())
        return;  // LCOV_EXCL_LINE

    adjustOwnerCountSigned(sponsor, -unsafeCast<std::int32_t>(count));
}

template <typename ViewT>
std::expected<AccountRootEntry<ApplyView>, TER>
AccountRootEntry<ViewT>::createPseudoAccount(
    ApplyView& view,
    UInt256 const& pseudoOwnerKey,
    SField const& ownerField,
    beast::Journal j)
    requires Base::kIsWritable
{
    [[maybe_unused]]
    auto const& fields = getPseudoAccountFields();
    XRPL_ASSERT(
        std::count_if(
            fields.begin(),
            fields.end(),
            [&ownerField](SField const* sf) -> bool { return *sf == ownerField; }) == 1,
        "xrpl::AccountRootEntry::createPseudoAccount : valid owner field");

    auto const accountId = pseudoAccountAddress(view, pseudoOwnerKey);
    if (accountId == beast::kZero)
        return std::unexpected(tecDUPLICATE);

    // Create pseudo-account.
    AccountRootEntry<ApplyView> account(accountId, view, j);
    account.newSle();
    account->setAccountID(sfAccount, accountId);
    account->setFieldAmount(sfBalance, STAmount{});

    // Pseudo-accounts can't submit transactions. With featureSingleAssetVault or
    // featureLendingProtocol, the sequence number is 0, which makes them easier to spot and
    // verify and adds an extra level of protection. Without them, it is the ledger sequence.
    std::uint32_t const seqno =                           //
        view.rules().enabled(featureSingleAssetVault) ||  //
            view.rules().enabled(featureLendingProtocol)  //
        ? 0                                               //
        : view.seq();
    account->setFieldU32(sfSequence, seqno);
    // Ignore reserves requirement, disable the master key, allow default
    // rippling, and enable deposit authorization to prevent payments into
    // pseudo-account.
    account->setFieldU32(sfFlags, lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth);
    // Link the pseudo-account with its owner object.
    account->setFieldH256(ownerField, pseudoOwnerKey);

    account.insertIntoView();

    return account;
}

template class AccountRootEntry<ReadView>;
template class AccountRootEntry<ApplyView>;

}  // namespace xrpl
