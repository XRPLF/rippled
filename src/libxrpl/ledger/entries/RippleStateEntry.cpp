#include <xrpl/ledger/entries/RippleStateEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
TER
RippleStateEntry<ViewT>::removeFromLedger(
    AccountID const& lowAccount,
    AccountID const& highAccount,
    EraseMode eraseMode)
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();

    // Detect legacy dirs. A line without the hint fields uses page 0.
    SLE const& sle = this->sleRef();
    std::uint64_t const uLowNode = sle.at(~sfLowNode).value_or(0);
    std::uint64_t const uHighNode = sle.at(~sfHighNode).value_or(0);

    JLOG(j.trace()) << "RippleStateEntry::removeFromLedger: Deleting ripple line: low";

    if (!view.dirRemove(keylet::ownerDir(lowAccount), uLowNode, this->sleRef().key(), false))
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    JLOG(j.trace()) << "RippleStateEntry::removeFromLedger: Deleting ripple line: high";

    if (!view.dirRemove(keylet::ownerDir(highAccount), uHighNode, this->sleRef().key(), false))
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    removeSponsorFromLedgerEntry(this->mutableRawSle(), sfHighSponsor);
    removeSponsorFromLedgerEntry(this->mutableRawSle(), sfLowSponsor);

    JLOG(j.trace()) << "RippleStateEntry::removeFromLedger: Deleting ripple line: state";
    if (eraseMode == EraseMode::Persistent)
    {
        view.erasePersistent(this->mutableRawSle());
    }
    else
    {
        this->eraseFromView();
    }

    return tesSUCCESS;
}

template class RippleStateEntry<ReadView>;
template class RippleStateEntry<ApplyView>;

}  // namespace xrpl
