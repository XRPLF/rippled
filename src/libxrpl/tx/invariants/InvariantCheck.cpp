#include <xrpl/tx/invariants/InvariantCheck.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STVector256.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/TxSettings.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/invariants/InvariantCheckPrivilege.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace xrpl {

#pragma push_macro("UNWRAP")
#undef UNWRAP
#pragma push_macro("TRANSACTION")
#undef TRANSACTION

#define UNWRAP(...) __VA_ARGS__
#define TRANSACTION(tag, value, name, settings, ...)                                  \
    case tag: {                                                                       \
        return ((TxSettings UNWRAP settings).privileges & priv) != Privilege::NoPriv; \
    }

bool
hasPrivilege(STTx const& tx, Privilege priv)
{
    switch (tx.getTxnType())
    {
#include <xrpl/protocol/detail/transactions.macro>

        // Deprecated types
        default:
            return false;
    }
};

#undef TRANSACTION
#pragma pop_macro("TRANSACTION")
#undef UNWRAP
#pragma pop_macro("UNWRAP")

// Returns the human-readable name of a ledger entry's type, falling back to
// the numeric type if the format is somehow unknown.
static std::string
ledgerEntryTypeName(SLE const& sle)
{
    auto const item = LedgerFormats::getInstance().findByType(sle.getType());

    if (item == nullptr)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::ledgerEntryTypeName : ledger entry has no known ledger format");
        return std::to_string(sle.getType());
        // LCOV_EXCL_STOP
    }
    return item->getName();
}

void
TransactionFeeCheck::visitEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // nothing to do
}

bool
TransactionFeeCheck::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const fee,
    ReadView const&,
    beast::Journal const& j)
{
    // We should never charge a negative fee
    if (fee.drops() < 0)
    {
        JLOG(j.fatal()) << "Invariant failed: fee paid was negative: " << fee.drops();
        return false;
    }

    // We should never charge a fee that's greater than or equal to the
    // entire XRP supply.
    if (fee >= kInitialXrp)
    {
        JLOG(j.fatal()) << "Invariant failed: fee paid exceeds system limit: " << fee.drops();
        return false;
    }

    // We should never charge more for a transaction than the transaction
    // authorizes. It's possible to charge less in some circumstances.
    if (fee > tx.getFieldAmount(sfFee).xrp())
    {
        JLOG(j.fatal()) << "Invariant failed: fee paid is " << fee.drops()
                        << " exceeds fee specified in transaction.";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
XRPNotCreated::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    /* We go through all modified ledger entries, looking only at account roots,
     * escrow payments, payment channels, and coupon pools. We remove from the total any
     * previous XRP values and add to the total any new XRP values. The net
     * balance of a payment channel is computed from two fields (amount and
     * balance) and deletions are ignored for paychan and escrow because the
     * amount fields have not been adjusted for those in the case of deletion.
     */
    if (before)
    {
        switch (before->getType())
        {
            case ltACCOUNT_ROOT:
                drops_ -= (*before)[sfBalance].xrp().drops();
                break;
            case ltPAYCHAN:
                if (isXRP((*before)[sfAmount]))
                    drops_ -= ((*before)[sfAmount] - (*before)[sfBalance]).xrp().drops();
                break;
            case ltESCROW:
                if (isXRP((*before)[sfAmount]))
                    drops_ -= (*before)[sfAmount].xrp().drops();
                break;
            case ltREPO:
                // A closed repo has already returned its collateral.
                if (!before->isFieldPresent(sfAmount) && isXRP((*before)[sfCollateralAmount]))
                    drops_ -= (*before)[sfCollateralAmount].xrp().drops();
                break;
            case ltCOUPON_SCHEDULE:
                if (isXRP((*before)[sfPoolAmount]))
                    drops_ -= (*before)[sfPoolAmount].xrp().drops();
                break;
            case ltOPTION_OFFER:
                if (before->isFieldPresent(sfAmount) && isXRP((*before)[sfAmount]))
                    drops_ -= (*before)[sfAmount].xrp().drops();
                break;
            case ltSPONSORSHIP:
                if (before->isFieldPresent(sfFeeAmount))
                {
                    XRPL_ASSERT(
                        isXRP((*before)[sfFeeAmount]),
                        "XRPNotCreated::visitEntry : Sponsorship.FeeAmount is XRP");
                    drops_ -= (*before)[sfFeeAmount].xrp().drops();
                }
                break;
            default:
                break;
        }
    }

    if (!after)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::XRPNotCreated::visitEntry : after can't be null");
        return;
        // LCOV_EXCL_STOP
    }
    switch (after->getType())
    {
        case ltACCOUNT_ROOT:
            drops_ += (*after)[sfBalance].xrp().drops();
            break;
        case ltPAYCHAN:
            if (!isDelete && isXRP((*after)[sfAmount]))
                drops_ += ((*after)[sfAmount] - (*after)[sfBalance]).xrp().drops();
            break;
        case ltESCROW:
            if (!isDelete && isXRP((*after)[sfAmount]))
                drops_ += (*after)[sfAmount].xrp().drops();
            break;
        case ltREPO:
            if (!isDelete && !after->isFieldPresent(sfAmount) &&
                isXRP((*after)[sfCollateralAmount]))
                drops_ += (*after)[sfCollateralAmount].xrp().drops();
            break;
        case ltCOUPON_SCHEDULE:
            if (!isDelete && isXRP((*after)[sfPoolAmount]))
                drops_ += (*after)[sfPoolAmount].xrp().drops();
            break;
        case ltOPTION_OFFER:
            if (!isDelete && after->isFieldPresent(sfAmount) && isXRP((*after)[sfAmount]))
                drops_ += (*after)[sfAmount].xrp().drops();
            break;
        case ltSPONSORSHIP:
            if (!isDelete && after->isFieldPresent(sfFeeAmount))
            {
                XRPL_ASSERT(
                    isXRP((*after)[sfFeeAmount]),
                    "XRPNotCreated::visitEntry : Sponsorship.FeeAmount is XRP");
                drops_ += (*after)[sfFeeAmount].xrp().drops();
            }
            break;
        default:
            break;
    }
}

bool
XRPNotCreated::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const fee,
    ReadView const&,
    beast::Journal const& j) const
{
    // drops_ is a full-width running total, so a value that would have wrapped a
    // 64-bit accumulator is caught here.

    // The net change should never be positive, as this would mean that the
    // transaction created XRP out of thin air. That's not possible.
    if (drops_ > 0)
    {
        JLOG(j.fatal()) << "Invariant failed: XRP net change was positive: " << drops_;
        return false;
    }

    // The negative of the net change should be equal to actual fee charged.
    if (-drops_ != fee.drops())
    {
        JLOG(j.fatal()) << "Invariant failed: XRP net change of " << drops_ << " doesn't match fee "
                        << fee.drops();
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
XRPBalanceChecks::visitEntry(bool, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const isBad = [](STAmount const& balance) {
        if (!balance.native())
            return true;

        auto const drops = balance.xrp();

        // Can't have more than the number of drops instantiated
        // in the genesis ledger.
        if (drops > kInitialXrp)
            return true;

        // Can't have a negative balance (0 is OK)
        if (drops < XRPAmount{0})
            return true;

        return false;
    };

    if (before && before->getType() == ltACCOUNT_ROOT)
        bad_ |= isBad((*before)[sfBalance]);

    if (after && after->getType() == ltACCOUNT_ROOT)
        bad_ |= isBad((*after)[sfBalance]);
}

bool
XRPBalanceChecks::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (bad_)
    {
        JLOG(j.fatal()) << "Invariant failed: incorrect account XRP balance";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
NoBadOffers::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const isBad = [](STAmount const& pays, STAmount const& gets) {
        // An offer should never be negative
        if (pays < beast::kZero)
            return true;

        if (gets < beast::kZero)
            return true;

        // Can't have an XRP to XRP offer:
        return pays.native() && gets.native();
    };

    if (before && before->getType() == ltOFFER)
        bad_ |= isBad((*before)[sfTakerPays], (*before)[sfTakerGets]);

    if (after && after->getType() == ltOFFER)
        bad_ |= isBad((*after)[sfTakerPays], (*after)[sfTakerGets]);
}

bool
NoBadOffers::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (bad_)
    {
        JLOG(j.fatal()) << "Invariant failed: offer with a bad amount";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
ValidContingentOffers::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // Only a modification (present before and after) can violate a floor.
    // A full consumption deletes the offer; an untouched offer is unchanged.
    if (isDelete || !before || !after)
        return;

    if (after->getType() != ltOFFER)
        return;

    // A partial fill reduces TakerGets; an all-or-none offer must not be
    // reduced while it remains on the ledger.
    if (after->isFlag(lsfAllOrNone))
    {
        if ((*before)[sfTakerGets] != (*after)[sfTakerGets])
            bad_ = true;
        return;
    }

    // A minimum-quantity offer may be reduced, but never by less than
    // min(sfMinQuantity, its prior remaining size).
    if (after->isFieldPresent(sfMinQuantity))
    {
        STAmount const beforeGets = (*before)[sfTakerGets];
        STAmount const afterGets = (*after)[sfTakerGets];
        if (beforeGets == afterGets)
            return;
        STAmount const reduction = beforeGets - afterGets;
        STAmount const floor = std::min((*after)[sfMinQuantity], beforeGets);
        if (reduction < floor)
            bad_ = true;
    }
}

bool
ValidContingentOffers::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (bad_)
    {
        JLOG(j.fatal()) << "Invariant failed: contingent offer reduced below its floor";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
NoZeroEscrow::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const isBad = [](STAmount const& amount) {
        // XRP case
        if (amount.native())
        {
            if (amount.xrp() <= XRPAmount{0})
                return true;

            if (amount.xrp() >= kInitialXrp)
                return true;
        }
        else
        {
            return amount.asset().visit(
                [&](Issue const& issue) {
                    // IOU case
                    if (amount <= beast::kZero)
                        return true;

                    if (badCurrency() == issue.currency)
                        return true;

                    return false;
                }

                // MPT case
                ,
                [&](MPTIssue const&) {
                    if (amount <= beast::kZero)
                        return true;

                    if (amount.mpt() > MPTAmount{kMaxMpTokenAmount})
                        return true;  // LCOV_EXCL_LINE

                    return false;
                });
        }
        return false;
    };

    if (before && before->getType() == ltESCROW)
        bad_ |= isBad((*before)[sfAmount]);

    if (after && after->getType() == ltESCROW)
        bad_ |= isBad((*after)[sfAmount]);

    auto const checkAmount = [this](std::int64_t amount) {
        if (amount > kMaxMpTokenAmount || amount < 0)
            bad_ |= true;
    };

    bool const overwriteFixEnabled = isFeatureEnabled(fixCleanup3_1_3, true);

    if (after && after->getType() == ltMPTOKEN_ISSUANCE)
    {
        auto const outstanding = (*after)[sfOutstandingAmount];
        checkAmount(outstanding);
        if (auto const locked = (*after)[~sfLockedAmount])
        {
            checkAmount(*locked);
            bool const isBad = outstanding < *locked;
            if (overwriteFixEnabled)
            {
                bad_ |= isBad;
            }
            else
            {
                bad_ = isBad;
            }
        }
    }

    if (after && after->getType() == ltMPTOKEN)
    {
        auto const mptAmount = (*after)[sfMPTAmount];
        checkAmount(mptAmount);
        if (auto const locked = (*after)[~sfLockedAmount])
        {
            checkAmount(*locked);
        }
    }
}

bool
NoZeroEscrow::finalize(
    STTx const& txn,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (bad_)
    {
        JLOG(j.fatal()) << "Invariant failed: escrow specifies invalid amount";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
ValidPaymentChannel::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // Only token channels are constrained here; XRP channels are covered by the
    // XRP conservation invariants. A deleted channel has nothing to check.
    if (isDelete || !after || after->getType() != ltPAYCHAN)
        return;

    auto const& amount = (*after)[sfAmount];
    if (isXRP(amount))
        return;

    auto const& balance = (*after)[sfBalance];

    // Amount and balance must name the same asset, both non-negative, and the
    // paid-out balance must never exceed the locked amount.
    if (amount.asset() != balance.asset() || amount < beast::kZero || balance < beast::kZero ||
        amount < balance)
    {
        bad_ = true;
        return;
    }

    // The channel's asset must never change and its paid-out balance must
    // never decrease.
    if (before)
    {
        auto const& beforeBalance = (*before)[sfBalance];
        if (beforeBalance.asset() != balance.asset() || balance < beforeBalance)
            bad_ = true;
    }
}

bool
ValidPaymentChannel::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    // Token channels only exist once the amendment is active.
    if (!view.rules().enabled(featureTokenPaychan))
        return true;

    if (bad_)
    {
        JLOG(j.fatal()) << "Invariant failed: payment channel amount/balance inconsistent";
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------

void
AccountRootsNotDeleted::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef)
{
    if (isDelete && before && before->getType() == ltACCOUNT_ROOT)
        accountsDeleted_++;
}

bool
AccountRootsNotDeleted::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    // AMM account root can be deleted as the result of AMM withdraw/delete
    // transaction when the total AMM LP Tokens balance goes to 0.
    // A successful AccountDelete or AMMDelete MUST delete exactly
    // one account root.
    if (hasPrivilege(tx, Privilege::MustDeleteAcct) && isTesSuccess(result))
    {
        if (accountsDeleted_ == 1)
            return true;

        if (accountsDeleted_ == 0)
        {
            JLOG(j.fatal()) << "Invariant failed: account deletion "
                               "succeeded without deleting an account";
        }
        else
        {
            JLOG(j.fatal()) << "Invariant failed: account deletion "
                               "succeeded but deleted multiple accounts!";
        }
        return false;
    }

    // A successful AMMWithdraw/AMMClawback MAY delete one account root
    // when the total AMM LP Tokens balance goes to 0. Not every AMM withdraw
    // deletes the AMM account, accountsDeleted_ is set if it is deleted.
    if (hasPrivilege(tx, Privilege::MayDeleteAcct) && isTesSuccess(result) && accountsDeleted_ == 1)
        return true;

    if (accountsDeleted_ == 0)
        return true;

    JLOG(j.fatal()) << "Invariant failed: an account root was deleted";
    return false;
}

//------------------------------------------------------------------------------

void
AccountRootsDeletedClean::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (isDelete && before && before->getType() == ltACCOUNT_ROOT)
        accountsDeleted_.emplace_back(before, after);
}

bool
AccountRootsDeletedClean::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    // Always check for objects in the ledger, but to prevent differing
    // transaction processing results, however unlikely, only fail if the
    // feature is enabled. Enabled, or not, though, a fatal-level message will
    // be logged
    [[maybe_unused]] bool const enforce = view.rules().enabled(fixCleanup3_2_0) ||
        view.rules().enabled(featureSponsor) || view.rules().enabled(featureSingleAssetVault) ||
        view.rules().enabled(featureLendingProtocol);

    auto const objectExists = [&view, enforce, &j](auto const& keylet) {
        (void)enforce;
        if (auto const sle = view.read(keylet))
        {
            // Finding the object is bad
            JLOG(j.fatal()) << "Invariant failed: account deletion left behind a "
                            << ledgerEntryTypeName(*sle) << " object";
            // The comment above starting with "assert(enforce)" explains this
            // assert.
            XRPL_ASSERT(
                enforce,
                "xrpl::AccountRootsDeletedClean::finalize::objectExists : "
                "account deletion left no objects behind");
            return true;
        }
        return false;
    };

    for (auto const& [before, after] : accountsDeleted_)
    {
        auto const accountID = before->getAccountID(sfAccount);
        // An account should not be deleted with a balance
        if (after->at(sfBalance) != beast::kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: account deletion left "
                               "behind a non-zero balance";
            XRPL_ASSERT(
                enforce,
                "xrpl::AccountRootsDeletedClean::finalize : "
                "deleted account has zero balance");
            if (enforce)
                return false;
        }
        // An account should not be deleted with a non-zero owner count
        if (after->at(sfOwnerCount) != 0)
        {
            JLOG(j.fatal()) << "Invariant failed: account deletion left "
                               "behind a non-zero owner count";
            XRPL_ASSERT(
                enforce,
                "xrpl::AccountRootsDeletedClean::finalize : "
                "deleted account has zero owner count");
            if (enforce)
                return false;
        }
        // An account should not be deleted with sponsorship fields
        if (after->isFieldPresent(sfSponsoredOwnerCount) ||
            after->isFieldPresent(sfSponsoringOwnerCount) ||
            after->isFieldPresent(sfSponsoringAccountCount) || after->isFieldPresent(sfSponsor))
        {
            JLOG(j.fatal()) << "Invariant failed: account deletion left "
                               "behind a sponsorship field";
            XRPL_ASSERT(
                enforce,
                "xrpl::AccountRootsDeletedClean::finalize : "
                "deleted account has no sponsorship fields");
            if (enforce)
                return false;
        }
        // Simple types
        for (auto const& keyletDesc : kDirectAccountKeylets)
        {
            if (objectExists(std::invoke(keyletDesc.function, accountID)) && enforce)
                return false;
        }

        {
            // NFT pages. nftpage_min and nftpage_max were already explicitly
            // checked above as entries in directAccountKeylets. This uses
            // view.succ() to check for any NFT pages in between the two
            // endpoints.
            Keylet const first = keylet::nftokenPageMin(accountID);
            Keylet const last = keylet::nftokenPageMax(accountID);

            std::optional<UInt256> key = view.succ(first.key, last.key.next());

            // current page
            if (key && objectExists(Keylet{ltNFTOKEN_PAGE, *key}) && enforce)
                return false;
        }

        // If the account is a pseudo account, then the linked object must
        // also be deleted. e.g. AMM, Vault, etc.
        for (auto const& field : getPseudoAccountFields())
        {
            if (before->isFieldPresent(*field))
            {
                auto const key = before->getFieldH256(*field);
                if (objectExists(keylet::unchecked(key)) && enforce)
                    return false;
            }
        }
    }

    return true;
}

//------------------------------------------------------------------------------

void
LedgerEntryTypesMatch::visitEntry(bool, SLE::ConstRef before, SLE::ConstRef after)
{
    if (before && after && before->getType() != after->getType())
        typeMismatch_ = true;

    if (after)
    {
#pragma push_macro("LEDGER_ENTRY")
#undef LEDGER_ENTRY

#define LEDGER_ENTRY(tag, ...) case tag:

        switch (after->getType())
        {
#include <xrpl/protocol/detail/ledger_entries.macro>

            break;
            default:
                invalidTypeAdded_ = true;
                break;
        }

#undef LEDGER_ENTRY
#pragma pop_macro("LEDGER_ENTRY")
    }
}

bool
LedgerEntryTypesMatch::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if ((!typeMismatch_) && (!invalidTypeAdded_))
        return true;

    if (typeMismatch_)
    {
        JLOG(j.fatal()) << "Invariant failed: ledger entry type mismatch";
    }

    if (invalidTypeAdded_)
    {
        JLOG(j.fatal()) << "Invariant failed: invalid ledger entry type added";
    }

    return false;
}

//------------------------------------------------------------------------------

void
NoXRPTrustLines::visitEntry(bool, SLE::ConstRef, SLE::ConstRef after)
{
    bool const overwriteFixEnabled = isFeatureEnabled(fixCleanup3_1_3, true);

    if (after && after->getType() == ltRIPPLE_STATE)
    {
        // checking the issue directly here instead of
        // relying on .native() just in case native somehow
        // were systematically incorrect
        bool const isXrp = after->getFieldAmount(sfLowLimit).asset() == xrpIssue() ||
            after->getFieldAmount(sfHighLimit).asset() == xrpIssue();
        if (overwriteFixEnabled)
        {
            xrpTrustLine_ |= isXrp;
        }
        else
        {
            xrpTrustLine_ = isXrp;
        }
    }
}

bool
NoXRPTrustLines::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (!xrpTrustLine_)
        return true;

    JLOG(j.fatal()) << "Invariant failed: an XRP trust line was created";
    return false;
}

//------------------------------------------------------------------------------

void
NoDeepFreezeTrustLinesWithoutFreeze::visitEntry(bool, SLE::ConstRef, SLE::ConstRef after)
{
    if (after && after->getType() == ltRIPPLE_STATE)
    {
        bool const overwriteFixEnabled = isFeatureEnabled(fixCleanup3_1_3, true);

        bool const lowFreeze = after->isFlag(lsfLowFreeze);
        bool const lowDeepFreeze = after->isFlag(lsfLowDeepFreeze);

        bool const highFreeze = after->isFlag(lsfHighFreeze);
        bool const highDeepFreeze = after->isFlag(lsfHighDeepFreeze);

        bool const bad = (lowDeepFreeze && !lowFreeze) || (highDeepFreeze && !highFreeze);
        if (overwriteFixEnabled)
        {
            deepFreezeWithoutFreeze_ |= bad;
        }
        else
        {
            deepFreezeWithoutFreeze_ = bad;
        }
    }
}

bool
NoDeepFreezeTrustLinesWithoutFreeze::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j) const
{
    if (!deepFreezeWithoutFreeze_)
        return true;

    JLOG(j.fatal()) << "Invariant failed: a trust line with deep freeze flag "
                       "without normal freeze was created";
    return false;
}

//------------------------------------------------------------------------------

void
ValidNewAccountRoot::visitEntry(bool, SLE::ConstRef before, SLE::ConstRef after)
{
    if (!before && after->getType() == ltACCOUNT_ROOT)
    {
        accountsCreated_++;
        accountSeq_ = (*after)[sfSequence];
        pseudoAccount_ = isPseudoAccount(after);
        flags_ = after->getFlags();
    }
}

bool
ValidNewAccountRoot::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (accountsCreated_ == 0)
        return true;

    if (accountsCreated_ > 1)
    {
        JLOG(j.fatal()) << "Invariant failed: multiple accounts "
                           "created in a single transaction";
        return false;
    }

    // From this point on we know exactly one account was created.
    if (hasPrivilege(tx, Privilege::CreateAcct | Privilege::CreatePseudoAcct) &&
        isTesSuccess(result))
    {
        bool const pseudoAccount =
            (pseudoAccount_ &&
             (view.rules().enabled(featureSingleAssetVault) ||
              view.rules().enabled(featureLendingProtocol)));

        if (pseudoAccount && !hasPrivilege(tx, Privilege::CreatePseudoAcct))
        {
            JLOG(j.fatal()) << "Invariant failed: pseudo-account created by a "
                               "wrong transaction type";
            return false;
        }

        std::uint32_t const startingSeq = pseudoAccount ? 0 : view.seq();

        if (accountSeq_ != startingSeq)
        {
            JLOG(j.fatal()) << "Invariant failed: account created with "
                               "wrong starting sequence number";
            return false;
        }

        if (pseudoAccount)
        {
            std::uint32_t const base = (lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth);
            bool valid = (flags_ == base);
            if (!valid && view.rules().enabled(fixTokenEscrowV1_1))
                valid = (flags_ == (base | lsfAllowTrustLineLocking));
            if (!valid)
            {
                JLOG(j.fatal()) << "Invariant failed: pseudo-account created with "
                                   "wrong flags";
                return false;
            }
        }

        return true;
    }

    JLOG(j.fatal()) << "Invariant failed: account root created illegally";
    return false;
}  // namespace xrpl

//------------------------------------------------------------------------------

static std::optional<STAmount>
clawbackTrustLineBalanceInHolderTerms(
    SLE::const_pointer const& sle,
    AccountID const& holder,
    AccountID const& issuer,
    Currency const& currency)
{
    if (!sle)
        return STAmount{Issue{currency, issuer}};

    if (sle->getType() != ltRIPPLE_STATE ||
        sle->key() != keylet::trustLine(holder, issuer, currency).key)
    {
        return std::nullopt;
    }

    STAmount balance = sle->getFieldAmount(sfBalance);
    if (holder > issuer)
        balance.negate();
    balance.get<Issue>().account = issuer;
    return balance;
}

void
ValidClawback::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (before && before->getType() == ltRIPPLE_STATE)
    {
        trustlinesChanged_++;
        iou_.before = before;
    }

    if (!isDelete && after && after->getType() == ltRIPPLE_STATE)
        iou_.after = after;

    if (before && before->getType() == ltMPTOKEN)
    {
        mptokensChanged_++;
        mpt_.before = before;
    }

    if (!isDelete && after && after->getType() == ltMPTOKEN)
        mpt_.after = after;
}

bool
ValidClawback::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (tx.getTxnType() != ttCLAWBACK)
        return true;

    if (isTesSuccess(result))
    {
        if (trustlinesChanged_ > 1)
        {
            JLOG(j.fatal()) << "Invariant failed: more than one trustline changed.";
            return false;
        }

        if (mptokensChanged_ > 1)
        {
            JLOG(j.fatal()) << "Invariant failed: more than one mptokens changed.";
            return false;
        }

        bool const mptV2Enabled = view.rules().enabled(featureMPTokensV2);
        if (trustlinesChanged_ != 0 && mptokensChanged_ != 0)
        {
            JLOG(j.fatal()) << "Invariant failed: trustline and MPToken both changed.";
            if (mptV2Enabled)
                return false;
        }

        if (trustlinesChanged_ == 1 || (mptV2Enabled && mptokensChanged_ == 1))
        {
            STAmount const& amount = tx.getFieldAmount(sfAmount);

            return amount.asset().visit(
                [&](Issue const& issue) {
                    AccountID const issuer = tx.getAccountID(sfAccount);
                    AccountID const& holder = amount.getIssuer();
                    STAmount const holderBalance = accountHolds(
                        view, holder, issue.currency, issuer, FreezeHandling::IgnoreFreeze, j);

                    if (holderBalance.signum() < 0)
                    {
                        JLOG(j.fatal()) << "Invariant failed: trustline or MPT balance is negative";
                        return false;
                    }

                    if (!iou_.before)
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: trustline clawback changed the wrong line";
                        return !mptV2Enabled;
                    }

                    auto const beforeBalance = clawbackTrustLineBalanceInHolderTerms(
                        iou_.before, holder, issuer, issue.currency);
                    auto const afterBalance = clawbackTrustLineBalanceInHolderTerms(
                        iou_.after, holder, issuer, issue.currency);
                    if (!beforeBalance || !afterBalance)
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: trustline clawback changed the wrong line";
                        return !mptV2Enabled;
                    }

                    STAmount clawAmount = amount;
                    clawAmount.get<Issue>().account = issuer;
                    if (clawAmount <= beast::kZero)
                    {
                        JLOG(j.fatal()) << "Invariant failed: trustline clawback amount is invalid";
                        return !mptV2Enabled;
                    }

                    // IOU balances keep 16 significant digits, so a clawback
                    // much smaller than the balance changes it by a rounded
                    // amount, possibly zero. Compare with the same rounded
                    // subtraction the balance update performs.
                    if (*afterBalance > *beforeBalance ||
                        *afterBalance != *beforeBalance - std::min(*beforeBalance, clawAmount))
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: trustline clawback balance change is invalid";
                        return !mptV2Enabled;
                    }

                    return true;
                },
                [&](MPTIssue const& issue) {
                    auto const holder = tx[~sfHolder];
                    if (!holder)
                    {
                        JLOG(j.fatal()) << "Invariant failed: MPT clawback missing holder";
                        return !mptV2Enabled;
                    }

                    if (!mpt_.before || !mpt_.after)
                    {
                        JLOG(j.fatal()) << "Invariant failed: MPT clawback token is missing";
                        return !mptV2Enabled;
                    }

                    if (mpt_.before->getAccountID(sfAccount) != *holder ||
                        mpt_.after->getAccountID(sfAccount) != *holder ||
                        (*mpt_.before)[sfMPTokenIssuanceID] != issue.getMptID() ||
                        (*mpt_.after)[sfMPTokenIssuanceID] != issue.getMptID())
                    {
                        JLOG(j.fatal()) << "Invariant failed: MPT clawback changed the wrong token";
                        return !mptV2Enabled;
                    }

                    auto const before = mpt_.before->getFieldU64(sfMPTAmount);
                    auto const after = mpt_.after->getFieldU64(sfMPTAmount);
                    if (amount.negative() || amount.mantissa() == 0)
                    {
                        JLOG(j.fatal()) << "Invariant failed: MPT clawback amount is invalid";
                        return !mptV2Enabled;
                    }
                    auto const clawAmount = amount.mantissa();

                    // MPT balances are unsigned, so validate the raw holder
                    // debit instead of routing through accountHolds().
                    if (after > before || (before - after) != std::min(before, clawAmount))
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: MPT clawback balance change is invalid";
                        return !mptV2Enabled;
                    }

                    return true;
                });
        }
    }
    else
    {
        if (trustlinesChanged_ != 0)
        {
            JLOG(j.fatal()) << "Invariant failed: some trustlines were changed "
                               "despite failure of the transaction.";
            return false;
        }

        if (mptokensChanged_ != 0)
        {
            JLOG(j.fatal()) << "Invariant failed: some mptokens were changed "
                               "despite failure of the transaction.";
            return false;
        }
    }

    return true;
}

//------------------------------------------------------------------------------

// Whether `entry` is the trust line or MPToken through which `account` holds
// `asset`. XRP has no such entry.
static bool
isHolding(SLE const& entry, Asset const& asset, AccountID const& account)
{
    return asset.visit(
        [&](Issue const& issue) {
            return !isXRP(issue) && keylet::trustLine(account, issue).check(entry);
        },
        [&](MPTIssue const& issue) {
            return keylet::mptoken(issue.getMptID(), account).check(entry);
        });
}

// Whether the issuance is the share issuance of a bin of the AMM.
static bool
isAMMBinIssuance(ReadView const& view, UInt256 const& ammID, SLE const& issuance)
{
    auto const binID =
        static_cast<std::int64_t>(issuance[sfSequence]) + static_cast<std::int64_t>(minBinID) - 1;
    if (binID < minBinID || binID > maxBinID)
        return false;
    auto const bin = view.read(keylet::ammBin(ammID, static_cast<std::int32_t>(binID)));
    return bin && bin->isFieldPresent(sfMPTokenIssuanceID) &&
        keylet::mptokenIssuance((*bin)[sfMPTokenIssuanceID]).key == issuance.key();
}

// Whether `entry`, linked into the owner directory of `pseudo`, belongs to the
// AMM, Vault, LoanBroker or PerpExchange that the pseudo-account was created for.
static bool
isOwnedByPseudoAccount(ReadView const& view, SLE const& pseudo, SLE const& entry)
{
    auto const pseudoAcctID = pseudo[sfAccount];

    if (pseudo.isFieldPresent(sfAMMID))
    {
        if (entry.getType() == ltAMM)
            return entry.key() == pseudo[sfAMMID];

        auto const amm = view.read(keylet::amm(pseudo[sfAMMID]));
        // An AMM is erased only together with its pseudo-account.
        // LCOV_EXCL_START
        if (!amm)
            return false;
        // LCOV_EXCL_STOP
        if (isHolding(entry, (*amm)[sfAsset], pseudoAcctID) ||
            isHolding(entry, (*amm)[sfAsset2], pseudoAcctID))
            return true;

        // A binned AMM owns its bins and the share issuance each bin names.
        if (entry.getType() == ltAMM_BIN)
            return entry[sfAMMID] == pseudo[sfAMMID];
        if (entry.getType() == ltMPTOKEN_ISSUANCE)
            return isAMMBinIssuance(view, pseudo[sfAMMID], entry);

        // The AMM issues LP tokens, so each liquidity provider's trust line
        // links into its directory.
        if (entry.getType() != ltRIPPLE_STATE)
            return false;
        auto const low = entry[sfLowLimit].getIssuer();
        auto const high = entry[sfHighLimit].getIssuer();
        auto const lpCurrency = (*amm)[sfLPTokenBalance].get<Issue>().currency;
        return (low == pseudoAcctID || high == pseudoAcctID) &&
            entry.key() == keylet::trustLine(low, high, lpCurrency).key;
    }

    if (pseudo.isFieldPresent(sfVaultID))
    {
        if (entry.getType() == ltLOAN_BROKER)
            return entry[sfVaultID] == pseudo[sfVaultID];

        auto const vault = view.read(keylet::vault(pseudo[sfVaultID]));
        if (!vault)
            return false;  // LCOV_EXCL_LINE
        if (keylet::mptokenIssuance((*vault)[sfShareMPTID]).check(entry) ||
            isHolding(entry, (*vault)[sfAsset], pseudoAcctID))
            return true;
        // The vault also issues the share of each debt class.
        if (vault->isFieldPresent(sfTranches))
        {
            for (auto const& tranche : vault->getFieldArray(sfTranches))
            {
                if (keylet::mptokenIssuance(tranche[sfShareMPTID]).check(entry))
                    return true;
            }
        }

        // A managed vault also holds the assets of its mandate.
        auto const manager = view.read(keylet::vaultManager(vault->key()));
        if (!manager)
            return false;
        for (auto const& mandate : manager->getFieldArray(sfMandate))
        {
            if (isHolding(entry, mandate[sfAsset], pseudoAcctID))
                return true;
        }
        return false;
    }

    if (pseudo.isFieldPresent(sfVaultManagerID))
    {
        // A vault manager's pseudo-account holds its first-loss cover in the
        // vault's asset.
        auto const manager = view.read(Keylet{ltVAULT_MANAGER, pseudo[sfVaultManagerID]});
        if (!manager)
            return false;  // LCOV_EXCL_LINE
        auto const vault = view.read(keylet::vault((*manager)[sfVaultID]));
        return vault && isHolding(entry, (*vault)[sfAsset], pseudoAcctID);
    }

    if (pseudo.isFieldPresent(sfLoanBrokerID))
    {
        if (entry.getType() == ltLOAN)
            return entry[sfLoanBrokerID] == pseudo[sfLoanBrokerID];

        auto const broker = view.read(keylet::loanBroker(pseudo[sfLoanBrokerID]));
        // A LoanBroker is erased only together with its pseudo-account.
        // LCOV_EXCL_START
        if (!broker)
            return false;
        // LCOV_EXCL_STOP
        if (auto const collateralAsset = (*broker)[~sfCollateralAsset];
            collateralAsset && isHolding(entry, *collateralAsset, pseudoAcctID))
            return true;
        auto const vault = view.read(keylet::vault((*broker)[sfVaultID]));
        // VaultDelete refuses a Vault whose pseudo-account directory still links a LoanBroker.
        // LCOV_EXCL_START
        if (!vault)
            return false;
        // LCOV_EXCL_STOP
        return isHolding(entry, (*vault)[sfAsset], pseudoAcctID);
    }

    if (pseudo.isFieldPresent(sfPerpExchangeID))
    {
        auto const exchange = view.read(keylet::perpExchange(pseudo[sfPerpExchangeID]));
        return exchange && isHolding(entry, (*exchange)[sfAsset], pseudoAcctID);
    }

    // A contract owns its Contract entry and, through the transactions it emits, may hold
    // anything an ordinary account can.
    if (pseudo.isFieldPresent(sfContractID))
        return true;

    if (pseudo.isFieldPresent(sfOptionPairID))
    {
        if (entry.getType() == ltOPTION_PAIR)
            return entry.key() == pseudo[sfOptionPairID];

        // The OptionPair holds the collateral of option writers in its two
        // assets.
        auto const pair = view.read(Keylet{ltOPTION_PAIR, pseudo[sfOptionPairID]});
        if (!pair)
            return false;  // LCOV_EXCL_LINE
        return isHolding(entry, (*pair)[sfAsset], pseudoAcctID) ||
            isHolding(entry, (*pair)[sfAsset2], pseudoAcctID);
    }

    // A new pseudo-account kind must say what it owns.
    return false;  // LCOV_EXCL_LINE
}

void
ValidPseudoAccounts::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (isDelete)
    {
        // Deletion is ignored
        return;
    }

    // Only owner directory pages carry sfOwner; book directories don't.
    if (after && after->getType() == ltDIR_NODE && after->isFieldPresent(sfOwner))
    {
        auto const& afterIndexes = after->getFieldV256(sfIndexes);
        std::vector<uint256> added;
        if (!before)
        {
            added.assign(afterIndexes.begin(), afterIndexes.end());
        }
        else
        {
            auto const& beforeIndexes = before->getFieldV256(sfIndexes);
            for (auto const& index : afterIndexes)
            {
                if (!std::ranges::contains(beforeIndexes, index))
                    added.push_back(index);
            }
        }

        if (!added.empty())
        {
            auto& owned = ownerDirAdditions_[after->getAccountID(sfOwner)];
            owned.insert(owned.end(), added.begin(), added.end());
        }
        return;
    }

    if (after && after->getType() == ltACCOUNT_ROOT)
    {
        bool const isPseudo = [&] {
            // isPseudoAccount checks that any of the pseudo-account fields are
            // set.
            if (isPseudoAccount(after))
                return true;
            // Not all pseudo-accounts have a zero sequence, but all accounts
            // with a zero sequence had better be pseudo-accounts.
            if (after->at(sfSequence) == 0)
                return true;

            return false;
        }();
        if (isPseudo)
        {
            // Pseudo accounts must have the following properties:
            // 1. Exactly one of the pseudo-account fields is set.
            // 2. The sequence number is not changed.
            // 3. The lsfDisableMaster, lsfDefaultRipple, and lsfDepositAuth
            //    flags are set.
            // 4. The RegularKey is not set.
            // 5. The SponsoredOwnerCount, SponsoringOwnerCount, SponsoringAccountCount, Sponsor
            //    fields are not set, except SponsoringAccountCount on a lease account.
            {
                std::vector<SField const*> const& fields = getPseudoAccountFields();

                auto const numFields = std::ranges::count_if(
                    fields,
                    [&after](SField const* sf) -> bool { return after->isFieldPresent(*sf); });
                if (numFields != 1)
                {
                    std::stringstream error;
                    error << "pseudo-account has " << numFields << " pseudo-account fields set";
                    errors_.emplace_back(error.str());
                }
            }
            if (before && before->at(sfSequence) != after->at(sfSequence) &&
                !after->isFieldPresent(sfContractID))
            {
                errors_.emplace_back("pseudo-account sequence changed");
            }
            if (!after->isFlag(lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth))
            {
                errors_.emplace_back("pseudo-account flags are not set");
            }
            if (after->isFieldPresent(sfRegularKey))
            {
                errors_.emplace_back("pseudo-account has a regular key");
            }
            // A lease account (sfLoanID, AccountLeasing) sponsors the reserves of
            // the accounts its lease created, so it may carry
            // SponsoringAccountCount, and no other sponsorship field.
            bool const mayCountAccounts = after->isFieldPresent(sfLoanID);
            if (after->isFieldPresent(sfSponsoredOwnerCount) ||
                after->isFieldPresent(sfSponsoringOwnerCount) || after->isFieldPresent(sfSponsor) ||
                (after->isFieldPresent(sfSponsoringAccountCount) && !mayCountAccounts))
            {
                errors_.emplace_back("pseudo-account has a sponsorship field");
            }
        }
    }
}

bool
ValidPseudoAccounts::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    bool const enforce = view.rules().enabled(featureSingleAssetVault);
    XRPL_ASSERT(
        errors_.empty() || enforce,
        "xrpl::ValidPseudoAccounts::finalize : no bad "
        "changes or enforce invariant");
    if (!errors_.empty())
    {
        for (auto const& error : errors_)
        {
            JLOG(j.fatal()) << "Invariant failed: " << error;
        }
        if (enforce)
            return false;
    }

    // Pre-fixCleanup3_5_0: what a pseudo-account owns is not checked.
    // Post-fixCleanup3_5_0: it may own only what belongs to its AMM, Vault or
    // LoanBroker.
    if (!view.rules().enabled(fixCleanup3_5_0))
        return true;

    for (auto const& [owner, indexes] : ownerDirAdditions_)
    {
        auto const root = view.read(keylet::account(owner));
        if (!root || !isPseudoAccount(root))
            continue;

        for (auto const& index : indexes)
        {
            auto const sle = view.read(keylet::unchecked(index));
            if (!sle)
            {
                JLOG(j.fatal()) << "Invariant failed: pseudo-account " << toBase58(owner)
                                << " owner directory links a missing object " << to_string(index);
                return false;
            }

            if (!isOwnedByPseudoAccount(view, *root, *sle))
            {
                JLOG(j.fatal()) << "Invariant failed: pseudo-account " << toBase58(owner)
                                << " may not own " << ledgerEntryTypeName(*sle) << " "
                                << to_string(index);
                return false;
            }
        }
    }

    return true;
}

//------------------------------------------------------------------------------

void
NoModifiedUnmodifiableFields::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (isDelete || !before)
    {
        // Creation and deletion are ignored
        return;
    }

    changedEntries_.emplace(before, after);
}

bool
NoModifiedUnmodifiableFields::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    auto const kFieldChanged = [&j, &tx](auto const& before, auto const& after, auto const& field) {
        bool const beforeField = before->isFieldPresent(field);
        bool const afterField = after->isFieldPresent(field);
        bool const changed =
            beforeField != afterField || (afterField && before->at(field) != after->at(field));
        if (changed)
        {
            JLOG(j.fatal()) << "Invariant failed: " << field.getName()
                            << " changed on immutable ledger entry in " << tx.getTransactionID();
        }
        return changed;
    };
    // An array field has no at(), so it is compared whole.
    auto const kArrayChanged = [&j, &tx](SLE const& before, SLE const& after, SField const& field) {
        STArray const& was = before.getFieldArray(field);
        STArray const& now = after.getFieldArray(field);
        bool const changed =
            before.isFieldPresent(field) != after.isFieldPresent(field) || !(was == now);
        if (changed)
        {
            JLOG(j.fatal()) << "Invariant failed: " << field.getName()
                            << " changed on immutable ledger entry in " << tx.getTransactionID();
        }
        return changed;
    };
    for (auto const& slePair : changedEntries_)
    {
        auto const& before = slePair.first;
        auto const& after = slePair.second;
        auto const type = after->getType();
        // featureLendingProtocol gates enforcement, not detection: changes are
        // always logged, but the transaction is only failed once the amendment
        // is enabled. Type-specific field lists may add their own gates (see
        // ltVAULT); the perpetual futures entries enforce under
        // featurePerpetualFutures.
        bool enforce = view.rules().enabled(featureLendingProtocol);
        bool bad = kFieldChanged(before, after, sfLedgerEntryType) ||
            kFieldChanged(before, after, sfLedgerIndex);
        switch (type)
        {
            case ltLOAN_BROKER:
                bad = bad || kFieldChanged(before, after, sfSequence) ||
                    kFieldChanged(before, after, sfOwnerNode) ||
                    kFieldChanged(before, after, sfVaultNode) ||
                    kFieldChanged(before, after, sfVaultID) ||
                    kFieldChanged(before, after, sfAccount) ||
                    kFieldChanged(before, after, sfOwner) ||
                    kFieldChanged(before, after, sfManagementFeeRate) ||
                    kFieldChanged(before, after, sfCoverRateMinimum) ||
                    kFieldChanged(before, after, sfCoverRateLiquidation);
                // LoanBroker flags (lsfLoanBrokerPrivate) only exist from
                // featureLendingProtocolV1_2 onwards and are set at creation.
                if (view.rules().enabled(featureLendingProtocolV1_2))
                    bad = bad || kFieldChanged(before, after, sfFlags);
                break;
            case ltVAULT_MANAGER:
                if (view.rules().enabled(featureManagedVault))
                {
                    bad = bad || kFieldChanged(before, after, sfVaultID) ||
                        kFieldChanged(before, after, sfAccount) ||
                        kFieldChanged(before, after, sfOwnerNode);
                }
                break;
            case ltVAULT_POSITION:
                if (view.rules().enabled(featureManagedVault))
                {
                    bad = bad || kFieldChanged(before, after, sfVaultID) ||
                        kFieldChanged(before, after, sfAsset) ||
                        kFieldChanged(before, after, sfOwnerNode);
                }
                break;
            case ltLOAN:
                // Only a LoanTransfer moves a Loan to another LoanBroker.
                if (tx.getTxnType() != ttLOAN_TRANSFER)
                {
                    bad = bad || kFieldChanged(before, after, sfLoanBrokerNode) ||
                        kFieldChanged(before, after, sfLoanBrokerID);
                }
                bad = bad || kFieldChanged(before, after, sfSequence) ||
                    kFieldChanged(before, after, sfOwnerNode) ||
                    kFieldChanged(before, after, sfBorrower) ||
                    kFieldChanged(before, after, sfLoanOriginationFee) ||
                    kFieldChanged(before, after, sfLoanServiceFee) ||
                    kFieldChanged(before, after, sfLatePaymentFee) ||
                    kFieldChanged(before, after, sfClosePaymentFee) ||
                    kFieldChanged(before, after, sfOverpaymentFee) ||
                    kFieldChanged(before, after, sfInterestRate) ||
                    kFieldChanged(before, after, sfLateInterestRate) ||
                    kFieldChanged(before, after, sfCloseInterestRate) ||
                    kFieldChanged(before, after, sfOverpaymentInterestRate) ||
                    kFieldChanged(before, after, sfStartDate) ||
                    kFieldChanged(before, after, sfPaymentInterval) ||
                    kFieldChanged(before, after, sfGracePeriod) ||
                    kFieldChanged(before, after, sfLoanScale);

                // lsfLoanOverpayment must never toggle. lsfLoanDefault may only
                // transition from unset to set, which combined with ValidLoan's rule that
                // only LoanManage may change it makes the flag write-once.
                if (view.rules().enabled(featureLendingProtocolV1_1))
                {
                    std::uint32_t const beforeFlags = before->getFlags();
                    std::uint32_t const afterFlags = after->getFlags();
                    bool const overpaymentChanged =
                        (beforeFlags & lsfLoanOverpayment) != (afterFlags & lsfLoanOverpayment);
                    if (overpaymentChanged)
                    {
                        JLOG(j.fatal()) << "Invariant failed: lsfLoanOverpayment flag "
                                           "toggled on immutable ledger entry in "
                                        << tx.getTransactionID();
                    }
                    bad = bad || overpaymentChanged;
                    bool const defaultCleared =
                        (beforeFlags & lsfLoanDefault) != 0 && (afterFlags & lsfLoanDefault) == 0;
                    if (defaultCleared)
                    {
                        JLOG(j.fatal()) << "Invariant failed: lsfLoanDefault flag "
                                           "cleared on immutable ledger entry in "
                                        << tx.getTransactionID();
                    }
                    bad = bad || defaultCleared;
                }
                break;
            case ltVAULT:
                /*
                 * All the fields below are only immutable from
                 * featureLendingProtocolV1_1 onwards; some of them only exist on
                 * V1_1 vaults. Before that amendment, sfAsset, sfAccount and
                 * sfShareMPTID are checked by VaultInvariant instead.
                 */
                if (view.rules().enabled(featureLendingProtocolV1_1))
                {
                    bad = bad || kFieldChanged(before, after, sfVaultKind) ||
                        kFieldChanged(before, after, sfSubscriptionDate) ||
                        kFieldChanged(before, after, sfRedemptionDate) ||
                        kFieldChanged(before, after, sfSequence) ||
                        kFieldChanged(before, after, sfOwnerNode) ||
                        kFieldChanged(before, after, sfOwner) ||
                        kFieldChanged(before, after, sfWithdrawalPolicy) ||
                        kFieldChanged(before, after, sfScale) ||
                        kFieldChanged(before, after, sfLEVersion) ||
                        kFieldChanged(before, after, sfAsset) ||
                        kFieldChanged(before, after, sfAccount) ||
                        kFieldChanged(before, after, sfShareMPTID);
                }
                break;
            case ltPERP_EXCHANGE:
                enforce = view.rules().enabled(featurePerpetualFutures);
                bad = bad || kFieldChanged(before, after, sfFlags) ||
                    kFieldChanged(before, after, sfOwner) ||
                    kFieldChanged(before, after, sfSequence) ||
                    kFieldChanged(before, after, sfAccount) ||
                    kFieldChanged(before, after, sfAsset) ||
                    kFieldChanged(before, after, sfScale) ||
                    kFieldChanged(before, after, sfDomainID) ||
                    kFieldChanged(before, after, sfLiquidationRewardMin) ||
                    kFieldChanged(before, after, sfLiquidationChunkMin) ||
                    kFieldChanged(before, after, sfOwnerNode);
                break;
            case ltPERP_MARKET:
                enforce = view.rules().enabled(featurePerpetualFutures);
                bad = bad || kFieldChanged(before, after, sfFlags) ||
                    kFieldChanged(before, after, sfExchangeID) ||
                    kFieldChanged(before, after, sfBaseAsset) ||
                    kFieldChanged(before, after, sfQuoteAsset) ||
                    kArrayChanged(*before, *after, sfIndexOracles) ||
                    kFieldChanged(before, after, sfIndexMaxLedgers) ||
                    kFieldChanged(before, after, sfPriceTick) ||
                    kFieldChanged(before, after, sfLotSize) ||
                    kFieldChanged(before, after, sfOwnerNode);
                break;
            case ltMARGIN_ACCOUNT:
                enforce = view.rules().enabled(featurePerpetualFutures);
                bad = bad || kFieldChanged(before, after, sfFlags) ||
                    kFieldChanged(before, after, sfAccount) ||
                    kFieldChanged(before, after, sfExchangeID) ||
                    kFieldChanged(before, after, sfOwnerNode);
                break;
            case ltMARGIN_POSITION:
                enforce = view.rules().enabled(featurePerpetualFutures);
                bad = bad || kFieldChanged(before, after, sfFlags) ||
                    kFieldChanged(before, after, sfMarginAccountID) ||
                    kFieldChanged(before, after, sfMarketID) ||
                    kFieldChanged(before, after, sfOwnerNode);
                break;
            case ltPERP_ORDER:
                enforce = view.rules().enabled(featurePerpetualFutures);
                bad = bad || kFieldChanged(before, after, sfFlags) ||
                    kFieldChanged(before, after, sfAccount) ||
                    kFieldChanged(before, after, sfSequence) ||
                    kFieldChanged(before, after, sfMarginAccountID) ||
                    kFieldChanged(before, after, sfMarketID) ||
                    kFieldChanged(before, after, sfLimitPrice) ||
                    kFieldChanged(before, after, sfExpiration) ||
                    kFieldChanged(before, after, sfBuilder) ||
                    kFieldChanged(before, after, sfBuilderFee) ||
                    kFieldChanged(before, after, sfBookDirectory) ||
                    kFieldChanged(before, after, sfBookNode) ||
                    kFieldChanged(before, after, sfOwnerNode);
                break;
            default:
                break;
        }
        XRPL_ASSERT(
            !bad || enforce,
            "xrpl::NoModifiedUnmodifiableFields::finalize : no bad "
            "changes or enforce invariant");
        if (bad)
        {
            JLOG(j.fatal()) << "Invariant failed: changed an unchangeable field for "
                            << tx.getTransactionID();
            if (enforce)
                return false;
        }
    }
    return true;
}

void
ValidAmounts::visitEntry(
    bool isDelete,
    std::shared_ptr<SLE const> const&,
    std::shared_ptr<SLE const> const& after)
{
    if (!isDelete && after)
        afterEntries_.push_back(after);
}

bool
ValidAmounts::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    bool const badLedgerEntry = std::ranges::any_of(
        afterEntries_, [&](auto const& sle) { return hasInvalidAmount(*sle, j); });

    if (badLedgerEntry)
    {
        JLOG(j.fatal())
            << "Invariant failed: ledger entry contains non-canonical MPT or XRP amount";
        return !view.rules().enabled(fixCleanup3_2_0);
    }

    return true;
}

void
ObjectHasPseudoAccount::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (!isDelete)
        return;

    // Before should never be null when isDelete = true
    if (!before)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ObjectHasPseudoAccount::visitEntry : deleted ledger entry missing before state");
        return;
        // LCOV_EXCL_STOP
    }

    switch (before->getType())
    {
        case ltAMM:
        case ltVAULT:
        case ltLOAN_BROKER:
        case ltPERP_EXCHANGE:
        case ltVAULT_MANAGER:
            deletedObjSles_.push_back(before);
            break;
        default:
            return;
    }
}

[[nodiscard]] bool
ObjectHasPseudoAccount::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (!view.rules().enabled(fixCleanup3_3_0))
        return true;

    if (deletedObjSles_.empty())
        return true;

    bool failed = false;
    for (auto const& sle : deletedObjSles_)
    {
        if (!sle->isFieldPresent(sfAccount))
        {
            JLOG(j.fatal()) << "Invariant failed: deleted " << ledgerEntryTypeName(*sle)
                            << " is missing pseudo-account field";
            failed = true;
            continue;
        }

        // The pseudo-account must NOT exist on the ledger after the object is deleted.
        if (view.exists(keylet::account(sle->getAccountID(sfAccount))))
        {
            JLOG(j.fatal()) << "Invariant failed: deleted " << ledgerEntryTypeName(*sle)
                            << " without deleting its pseudo-account";
            failed = true;
        }
    }

    return !failed;
}

}  // namespace xrpl
