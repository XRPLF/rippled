#include <xrpl/ledger/entries/RippleStateEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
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

template <typename ViewT>
TER
RippleStateEntry<ViewT>::create(
    ApplyView& view,
    bool const bSrcHigh,
    AccountID const& uSrcAccountID,
    AccountID const& uDstAccountID,
    UInt256 const& uIndex,
    SLE::Ref sleAccount,
    bool const bAuth,
    bool const bNoRipple,
    bool const bFreeze,
    bool bDeepFreeze,
    STAmount const& saBalance,
    STAmount const& saLimit,
    std::uint32_t uQualityIn,
    std::uint32_t uQualityOut,
    SLE::Ref sponsorSle,
    beast::Journal j)
    requires Base::kIsWritable
{
    JLOG(j.trace()) << "RippleStateEntry::create: " << to_string(uSrcAccountID) << ", "
                    << to_string(uDstAccountID) << ", " << saBalance.getFullText();

    auto const& uLowAccountID = !bSrcHigh ? uSrcAccountID : uDstAccountID;
    auto const& uHighAccountID = bSrcHigh ? uSrcAccountID : uDstAccountID;
    if (uLowAccountID == uHighAccountID)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::RippleStateEntry::create : trust line to self");
        if (view.rules().enabled(featureLendingProtocol))
            return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    RippleStateEntry sleRippleState(Keylet(ltRIPPLE_STATE, uIndex), view, j);
    sleRippleState.newSle();
    sleRippleState.insertIntoView();

    auto lowNode = view.dirInsert(
        keylet::ownerDir(uLowAccountID), sleRippleState->key(), describeOwnerDir(uLowAccountID));

    if (!lowNode)
        return tecDIR_FULL;  // LCOV_EXCL_LINE

    auto highNode = view.dirInsert(
        keylet::ownerDir(uHighAccountID), sleRippleState->key(), describeOwnerDir(uHighAccountID));

    if (!highNode)
        return tecDIR_FULL;  // LCOV_EXCL_LINE

    bool const bSetDst = saLimit.getIssuer() == uDstAccountID;
    bool const bSetHigh = bSrcHigh ^ bSetDst;

    XRPL_ASSERT(sleAccount, "xrpl::RippleStateEntry::create : non-null SLE");
    if (!sleAccount)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    XRPL_ASSERT(
        sleAccount->at(sfAccount) == (bSetHigh ? uHighAccountID : uLowAccountID),
        "xrpl::RippleStateEntry::create : matching account ID");
    AccountRootEntryW const slePeer(bSetHigh ? uLowAccountID : uHighAccountID, view);
    if (!slePeer)
        return tecNO_TARGET;

    // Remember deletion hints.
    sleRippleState->setFieldU64(sfLowNode, *lowNode);
    sleRippleState->setFieldU64(sfHighNode, *highNode);

    sleRippleState->setFieldAmount(bSetHigh ? sfHighLimit : sfLowLimit, saLimit);
    sleRippleState->setFieldAmount(
        bSetHigh ? sfLowLimit : sfHighLimit,
        STAmount(Issue{saBalance.get<Issue>().currency, bSetDst ? uSrcAccountID : uDstAccountID}));

    if (uQualityIn != 0u)
        sleRippleState->setFieldU32(bSetHigh ? sfHighQualityIn : sfLowQualityIn, uQualityIn);

    if (uQualityOut != 0u)
        sleRippleState->setFieldU32(bSetHigh ? sfHighQualityOut : sfLowQualityOut, uQualityOut);

    std::uint32_t uFlags = bSetHigh ? lsfHighReserve : lsfLowReserve;

    if (bAuth)
    {
        uFlags |= (bSetHigh ? lsfHighAuth : lsfLowAuth);
    }
    if (bNoRipple)
    {
        uFlags |= (bSetHigh ? lsfHighNoRipple : lsfLowNoRipple);
    }
    if (bFreeze)
    {
        uFlags |= (bSetHigh ? lsfHighFreeze : lsfLowFreeze);
    }
    if (bDeepFreeze)
    {
        uFlags |= (bSetHigh ? lsfHighDeepFreeze : lsfLowDeepFreeze);
    }

    if (!slePeer->isFlag(lsfDefaultRipple))
    {
        // The other side's default is no rippling.
        uFlags |= (bSetHigh ? lsfLowNoRipple : lsfHighNoRipple);
    }

    sleRippleState->setFieldU32(sfFlags, uFlags);
    increaseOwnerCount(view, sleAccount, sponsorSle, 1, j);

    addSponsorToLedgerEntry(
        sleRippleState.mutableRawSle(), sponsorSle, bSetHigh ? sfHighSponsor : sfLowSponsor);

    // Create the ripple balance.
    sleRippleState->setFieldAmount(sfBalance, bSetHigh ? -saBalance : saBalance);

    view.creditHookIOU(uSrcAccountID, uDstAccountID, saBalance, saBalance.zeroed());

    return tesSUCCESS;
}

template <typename ViewT>
TER
RippleStateEntry<ViewT>::removeIfEmpty(AccountID const& account, AccountID const& issuer)
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();

    bool const accountIsIssuer = account == issuer;
    if (!accountIsIssuer && this->sleRef().at(sfBalance).iou() != beast::kZero)
        return tecHAS_OBLIGATIONS;

    // Adjust the owner count(s)
    if (this->sleRef().isFlag(lsfLowReserve))
    {
        // Clear reserve for low account.
        AccountRootEntryW sleLowAccount(this->sleRef().at(sfLowLimit).getIssuer(), view);
        if (!sleLowAccount)
        {
            // A line with a reserve flag set always has an owner account.
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::RippleStateEntry::removeIfEmpty : low account does not exist");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        auto const currentLowSponsor =
            getLedgerEntryReserveSponsor(view, this->rawSle(), sfLowSponsor);

        decreaseOwnerCount(view, sleLowAccount.mutableRawSle(), currentLowSponsor, 1, j);
        // It's not really necessary to clear the reserve flag, since the line
        // is about to be deleted, but this will make the metadata reflect an
        // accurate state at the time of deletion.
        this->sleRef().clearFlag(lsfLowReserve);
        removeSponsorFromLedgerEntry(this->mutableRawSle(), sfLowSponsor);
    }

    if (this->sleRef().isFlag(lsfHighReserve))
    {
        // Clear reserve for high account.
        AccountRootEntryW sleHighAccount(this->sleRef().at(sfHighLimit).getIssuer(), view);
        if (!sleHighAccount)
        {
            // A line with a reserve flag set always has an owner account.
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::RippleStateEntry::removeIfEmpty : high account does not exist");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        auto const currentHighSponsor =
            getLedgerEntryReserveSponsor(view, this->rawSle(), sfHighSponsor);

        decreaseOwnerCount(view, sleHighAccount.mutableRawSle(), currentHighSponsor, 1, j);
        // It's not really necessary to clear the reserve flag, since the line
        // is about to be deleted, but this will make the metadata reflect an
        // accurate state at the time of deletion.
        this->sleRef().clearFlag(lsfHighReserve);
        removeSponsorFromLedgerEntry(this->mutableRawSle(), sfHighSponsor);
    }

    return this->removeFromLedger(
        this->sleRef().at(sfLowLimit).getIssuer(), this->sleRef().at(sfHighLimit).getIssuer());
}

template class RippleStateEntry<ReadView>;
template class RippleStateEntry<ApplyView>;

}  // namespace xrpl
