#include <xrpl/ledger/entries/SponsorshipEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <optional>

namespace xrpl {

template <typename ViewT>
bool
SponsorshipEntry<ViewT>::hasBudget(
    std::optional<STAmount> const& feeAmountDelta,
    std::optional<std::int32_t> const& remainingOwnerCountDelta) const
{
    if (!this->exists())
    {
        if (feeAmountDelta.has_value() && *feeAmountDelta <= beast::kZero)
            return false;

        if (remainingOwnerCountDelta.has_value() && *remainingOwnerCountDelta <= 0)
            return false;
    }
    // If the transaction omits a field, it keeps whatever the existing object holds,
    // so fall back to the current SLE value when the tx does not set it.
    STAmount const currentFee =
        this->exists() ? this->sleRef().at(~sfFeeAmount).value_or(STAmount{0}) : STAmount{0};
    STAmount const newFee = currentFee + feeAmountDelta.value_or(STAmount{0});

    std::int64_t const newCount = totalRemainingOwnerCount(remainingOwnerCountDelta);

    return newFee > beast::kZero || newCount > 0;
}

template <typename ViewT>
TER
SponsorshipEntry<ViewT>::decrementPrefundedReserveCount(std::uint32_t const delta)
    requires Base::kIsWritable
{
    if (delta == 0)
        return tesSUCCESS;  // LCOV_EXCL_LINE

    auto const currentReserveCount = this->sleRef().at(~sfRemainingOwnerCount).valueOr(0u);
    if (currentReserveCount < delta)
    {
        // LCOV_EXCL_START
        // Already verified by checkReserve (sufficient RemainingOwnerCount).
        UNREACHABLE(
            "xrpl::SponsorshipEntry::decrementPrefundedReserveCount : invalid reserve count");
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    this->sleRef().at(sfRemainingOwnerCount) = currentReserveCount - delta;
    this->updateInView();
    return tesSUCCESS;
}

template <typename ViewT>
TER
SponsorshipEntry<ViewT>::removeFromLedger()
    requires Base::kIsWritable
{
    if (!this->exists())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::SponsorshipEntry::removeFromLedger : missing Sponsorship");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto& view = this->applyView();
    auto const j = this->journal();

    auto const sponsorID = this->sleRef().at(sfOwner);
    auto const sponseeID = this->sleRef().at(sfSponsee);

    // The sponsor owns the Sponsorship object, so deletion releases the
    // sponsor's owner reserve.
    AccountRootEntryW sponsorAccSle(sponsorID, view, j);
    if (!sponsorAccSle)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::SponsorshipEntry::removeFromLedger : missing sponsor account");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (!view.dirRemove(
            keylet::ownerDir(sponsorID), this->sleRef().at(sfOwnerNode), this->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal())
            << "SponsorshipEntry::removeFromLedger: Unable to delete Sponsorship from sponsor.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }
    if (!view.dirRemove(
            keylet::ownerDir(sponseeID), this->sleRef().at(sfSponseeNode), this->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal())
            << "SponsorshipEntry::removeFromLedger: Unable to delete Sponsorship from sponsee.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    decreaseOwnerCountForObject(view, sponsorAccSle.mutableRawSle(), this->mutableRawSle(), 1, j);

    // Return any prefunded fee amount to the sponsor before erasing the object.
    if (this->sleRef().isFieldPresent(sfFeeAmount))
    {
        STAmount const feeAmount = this->sleRef().at(sfFeeAmount);
        sponsorAccSle->at(sfBalance) += feeAmount;
        sponsorAccSle.updateInView();
    }

    this->eraseFromView();

    return tesSUCCESS;
}

template class SponsorshipEntry<ReadView>;
template class SponsorshipEntry<ApplyView>;

}  // namespace xrpl
