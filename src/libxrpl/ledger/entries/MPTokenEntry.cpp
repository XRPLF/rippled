#include <xrpl/ledger/entries/MPTokenEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
bool
MPTokenEntry<ViewT>::isFrozen(AccountID const& account, std::uint8_t depth) const
{
    auto const& view = this->readView();

    XRPL_ASSERT(
        this->sleRef().at(sfAccount) == account,
        "xrpl::MPTokenEntry::isFrozen : valid MPToken holder");

    MPTID const mptID = this->sleRef().at(sfMPTokenIssuanceID);
    auto const issuanceSle = view.read(keylet::mptokenIssuance(mptID));

    if ((issuanceSle && isGlobalFrozen(*issuanceSle)) || this->sleRef().isFlag(lsfMPTLocked))
        return true;

    if (issuanceSle)
        return isVaultPseudoAccountFrozen(view, account, *issuanceSle, depth);

    return isVaultPseudoAccountFrozen(view, account, MPTIssue{mptID}, depth);
}

template <typename ViewT>
TER
MPTokenEntry<ViewT>::create(
    ApplyView& view,
    MPTID const& mptIssuanceID,
    AccountID const& account,
    SLE::Ref sponsorSle,
    std::uint32_t flags)
    requires Base::kIsWritable
{
    MPTokenEntry mptoken(mptIssuanceID, account, view);

    auto const ownerNode =
        view.dirInsert(keylet::ownerDir(account), mptoken.keylet(), describeOwnerDir(account));

    if (!ownerNode)
        return tecDIR_FULL;  // LCOV_EXCL_LINE

    mptoken.newSle();
    mptoken->at(sfAccount) = account;
    mptoken->at(sfMPTokenIssuanceID) = mptIssuanceID;
    mptoken->at(sfFlags) = flags;
    mptoken->at(sfOwnerNode) = *ownerNode;

    addSponsorToLedgerEntry(mptoken.mutableRawSle(), sponsorSle);

    mptoken.insertIntoView();

    return tesSUCCESS;
}

template <typename ViewT>
bool
MPTokenEntry<ViewT>::hasObligations() const
{
    auto const& sle = this->sleRef();

    if (sle.at(sfMPTAmount) != 0 ||
        (this->readView().rules().enabled(fixCleanup3_1_3) &&
         sle[~sfLockedAmount].value_or(0) != 0))
        return true;

    // Don't delete if the token still has confidential balances.
    return sle.isFieldPresent(sfConfidentialBalanceInbox) ||
        sle.isFieldPresent(sfConfidentialBalanceSpending) ||
        sle.isFieldPresent(sfIssuerEncryptedBalance) ||
        sle.isFieldPresent(sfAuditorEncryptedBalance);
}

template <typename ViewT>
TER
MPTokenEntry<ViewT>::lockEscrow(STAmount const& amount)
    requires Base::kIsWritable
{
    auto const j = this->journal();
    auto const mptIssue = amount.get<MPTIssue>();
    AccountID const holder = this->sleRef().at(sfAccount);

    std::uint64_t const amt = this->sleRef().at(sfMPTAmount);
    auto const pay = amount.mpt().value();

    // Underflow check for subtraction.
    if (!canSubtract(STAmount(mptIssue, amt), STAmount(mptIssue, pay)))
    {  // LCOV_EXCL_START
        JLOG(j.error()) << "MPTokenEntry::lockEscrow: insufficient MPTAmount for "
                        << to_string(holder) << ": " << amt << " < " << pay;
        UNREACHABLE("xrpl::MPTokenEntry::lockEscrow : insufficient MPTAmount");
        return tecINTERNAL;
    }  // LCOV_EXCL_STOP

    this->sleRef()[sfMPTAmount] = amt - pay;

    // Overflow check for addition.
    uint64_t const locked = this->sleRef()[~sfLockedAmount].valueOr(0);

    if (!canAdd(STAmount(mptIssue, locked), STAmount(mptIssue, pay)))
    {  // LCOV_EXCL_START
        JLOG(j.error()) << "MPTokenEntry::lockEscrow: overflow on locked amount for "
                        << to_string(holder) << ": " << locked << " + " << pay;
        UNREACHABLE("xrpl::MPTokenEntry::lockEscrow : locked amount overflow");
        return tecINTERNAL;
    }  // LCOV_EXCL_STOP

    if (this->sleRef().isFieldPresent(sfLockedAmount))
    {
        this->sleRef().at(sfLockedAmount) += pay;
    }
    else
    {
        this->sleRef().setFieldU64(sfLockedAmount, pay);
    }

    this->updateInView();
    return tesSUCCESS;
}

template <typename ViewT>
TER
MPTokenEntry<ViewT>::unlockEscrow(STAmount const& grossAmount)
    requires Base::kIsWritable
{
    auto const j = this->journal();
    auto const& mptIssue = grossAmount.get<MPTIssue>();
    AccountID const holder = this->sleRef().at(sfAccount);

    if (!this->sleRef().isFieldPresent(sfLockedAmount))
    {  // LCOV_EXCL_START
        JLOG(j.error()) << "MPTokenEntry::unlockEscrow: no locked amount in MPToken for "
                        << to_string(holder);
        UNREACHABLE("xrpl::MPTokenEntry::unlockEscrow : no locked amount");
        return tecINTERNAL;
    }  // LCOV_EXCL_STOP

    std::uint64_t const locked = this->sleRef().at(sfLockedAmount);
    auto const delta = grossAmount.mpt().value();

    // Underflow check for subtraction.
    if (!canSubtract(STAmount(mptIssue, locked), STAmount(mptIssue, delta)))
    {  // LCOV_EXCL_START
        JLOG(j.error()) << "MPTokenEntry::unlockEscrow: insufficient locked amount for "
                        << to_string(holder) << ": " << locked << " < " << delta;
        UNREACHABLE("xrpl::MPTokenEntry::unlockEscrow : insufficient locked amount");
        return tecINTERNAL;
    }  // LCOV_EXCL_STOP

    auto const newLocked = locked - delta;
    if (newLocked == 0)
    {
        this->sleRef().makeFieldAbsent(sfLockedAmount);
    }
    else
    {
        this->sleRef().setFieldU64(sfLockedAmount, newLocked);
    }
    this->updateInView();
    return tesSUCCESS;
}

template class MPTokenEntry<ReadView>;
template class MPTokenEntry<ApplyView>;

}  // namespace xrpl
