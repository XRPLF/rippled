#include <xrpl/ledger/entries/AMMEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/entries/RippleStateEntry.h>
#include <xrpl/ledger/helpers/AMMHelpers.h>
#include <xrpl/ledger/helpers/RippleStateHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TER.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <tuple>
#include <utility>

namespace xrpl {

static TER
deleteAMMTrustLines(
    ApplyView& view,
    AccountID const& ammAccountID,
    std::uint16_t maxTrustlinesToDelete,
    beast::Journal j)
{
    return cleanupOnAccountDelete(
        view,
        keylet::ownerDir(ammAccountID),
        [&](LedgerEntryType nodeType,
            UInt256 const&,
            SLE::Pointer& sleItem) -> std::pair<TER, SkipEntry> {
            // Skip AMM and MPToken
            if (nodeType == ltAMM || nodeType == ltMPTOKEN)
                return {tesSUCCESS, SkipEntry::Yes};

            if (nodeType == ltRIPPLE_STATE)
            {
                // Trustlines must have zero balance
                if (sleItem->getFieldAmount(sfBalance) != beast::kZero)
                {
                    // LCOV_EXCL_START
                    JLOG(j.error()) << "deleteAMMObjects: deleting trustline with "
                                       "non-zero balance.";
                    return {tecINTERNAL, SkipEntry::No};
                    // LCOV_EXCL_STOP
                }

                RippleStateEntryW line(Keylet(ltRIPPLE_STATE, sleItem->key()), view, j);
                return {
                    deleteAMMTrustLine(
                        view, line, ammAccountID, j, {.eraseMode = EraseMode::Persistent}),
                    SkipEntry::No};
            }
            // LCOV_EXCL_START
            JLOG(j.error()) << "deleteAMMObjects: deleting non-trustline or non-MPT " << nodeType;
            return {tecINTERNAL, SkipEntry::No};
            // LCOV_EXCL_STOP
        },
        j,
        maxTrustlinesToDelete);
}

static TER
deleteAMMMPTokens(ApplyView& view, AccountID const& ammAccountID, beast::Journal j)
{
    return cleanupOnAccountDelete(
        view,
        keylet::ownerDir(ammAccountID),
        [&](LedgerEntryType nodeType,
            UInt256 const&,
            SLE::Pointer& sleItem) -> std::pair<TER, SkipEntry> {
            // Skip AMM
            if (nodeType == ltAMM)
                return {tesSUCCESS, SkipEntry::Yes};

            if (nodeType == ltMPTOKEN)
            {
                // MPT must have zero balance
                if (sleItem->getFieldU64(sfMPTAmount) != 0 ||
                    (*sleItem)[~sfLockedAmount].valueOr(0) != 0)
                {
                    // LCOV_EXCL_START
                    JLOG(j.error()) << "deleteAMMObjects: deleting MPT with "
                                       "non-zero balance.";
                    return {tecINTERNAL, SkipEntry::No};
                    // LCOV_EXCL_STOP
                }

                return {deleteAMMMPToken(view, sleItem, ammAccountID, j), SkipEntry::No};
            }
            if (nodeType == ltRIPPLE_STATE)
            {
                // Trustlines should have been deleted
                // LCOV_EXCL_START
                JLOG(j.error()) << "deleteAMMObjects: trustlines should have been deleted";
                return {tecINTERNAL, SkipEntry::No};
                // LCOV_EXCL_STOP
            }
            // LCOV_EXCL_START
            JLOG(j.error()) << "deleteAMMObjects: deleting non-trustline or non-MPT " << nodeType;
            return {tecINTERNAL, SkipEntry::No};
            // LCOV_EXCL_STOP
        },
        j,
        3);  // At most two MPToken plus AMM object
}

template <typename ViewT>
std::expected<std::tuple<STAmount, STAmount, STAmount>, TER>
AMMEntry<ViewT>::holds(
    std::optional<Asset> const& optAsset1,
    std::optional<Asset> const& optAsset2,
    FreezeHandling freezeHandling,
    AuthHandling authHandling) const
{
    auto const j = this->journal();
    auto const assets = [&] -> std::optional<std::pair<Asset, Asset>> {
        auto const asset1 = this->sleRef().at(sfAsset);
        auto const asset2 = this->sleRef().at(sfAsset2);
        if (optAsset1 && optAsset2)
        {
            if (invalidAMMAssetPair(
                    *optAsset1, *optAsset2, std::make_optional(std::make_pair(asset1, asset2))))
            {
                // This error can only be hit if the AMM is corrupted
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::AMMEntry::holds : invalid optAsset1 or optAsset2");
                return std::nullopt;
                // LCOV_EXCL_STOP
            }
            return std::make_optional(std::make_pair(*optAsset1, *optAsset2));
        }
        auto const singleAsset =
            [&asset1, &asset2](Asset checkIssue) -> std::optional<std::pair<Asset, Asset>> {
            if (checkIssue == asset1)
            {
                return std::make_optional(std::make_pair(asset1, asset2));
            }
            if (checkIssue == asset2)
            {
                return std::make_optional(std::make_pair(asset2, asset1));
            }
            // Unreachable unless AMM corrupted.
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::AMMEntry::holds : invalid asset");
            return std::nullopt;
            // LCOV_EXCL_STOP
        };
        if (optAsset1)
        {
            return singleAsset(*optAsset1);
        }
        if (optAsset2)
        {
            // Cannot have Amount2 without Amount.
            UNREACHABLE("xrpl::AMMEntry::holds : optAsset2 without optAsset1");  // LCOV_EXCL_LINE
            return singleAsset(*optAsset2);                                      // LCOV_EXCL_LINE
        }
        return std::make_optional(std::make_pair(asset1, asset2));
    }();
    if (!assets)
        return std::unexpected(tecAMM_INVALID_TOKENS);
    auto const [amount1, amount2] = ammPoolHolds(
        this->readView(),
        this->sleRef().at(sfAccount),
        assets->first,
        assets->second,
        freezeHandling,
        authHandling,
        j);
    return std::make_tuple(amount1, amount2, this->sleRef().at(sfLPTokenBalance));
}

template <typename ViewT>
STAmount
AMMEntry<ViewT>::lpHolds(AccountID const& lpAccount) const
{
    // This function looks similar to `accountHolds`. However, it only checks if
    // an LPToken holder has enough balance. On the other hand, `accountHolds`
    // checks if the underlying assets of LPToken are frozen with the
    // fixFrozenLPTokenTransfer amendment.

    auto const& view = this->readView();
    auto const j = this->journal();
    AccountID const ammAccount = this->sleRef().at(sfAccount);
    auto const currency = ammLPTCurrency(this->sleRef().at(sfAsset), this->sleRef().at(sfAsset2));
    STAmount amount;

    RippleStateEntryR const sle(lpAccount, ammAccount, currency, view);
    if (!sle)
    {
        amount.clear(Issue{currency, ammAccount});
        JLOG(j.trace()) << "AMMEntry::lpHolds: no SLE "
                        << " lpAccount=" << to_string(lpAccount)
                        << " amount=" << amount.getFullText();
    }
    else if (isFrozen(view, lpAccount, currency, ammAccount))
    {
        amount.clear(Issue{currency, ammAccount});
        JLOG(j.trace()) << "AMMEntry::lpHolds: frozen currency "
                        << " lpAccount=" << to_string(lpAccount)
                        << " amount=" << amount.getFullText();
    }
    else
    {
        amount = sle->getFieldAmount(sfBalance);
        if (lpAccount > ammAccount)
        {
            // Put balance in account terms.
            amount.negate();
        }
        amount.get<Issue>().account = ammAccount;

        JLOG(j.trace()) << "AMMEntry::lpHolds:"
                        << " lpAccount=" << to_string(lpAccount)
                        << " amount=" << amount.getFullText();
    }

    return view.balanceHookIOU(lpAccount, ammAccount, amount);
}

template <typename ViewT>
std::uint16_t
AMMEntry<ViewT>::tradingFee(AccountID const& account) const
{
    using namespace std::chrono;
    XRPL_ASSERT(
        this->sleRef().isFieldPresent(sfAuctionSlot),
        "xrpl::AMMEntry::tradingFee : auction present");
    if (this->sleRef().isFieldPresent(sfAuctionSlot))
    {
        auto const& auctionSlot =
            safeDowncast<STObject const&>(this->sleRef().peekAtField(sfAuctionSlot));
        // The slot has not expired.
        if (auto const expiration = auctionSlot[~sfExpiration];
            duration_cast<seconds>(this->readView().header().parentCloseTime.time_since_epoch())
                .count() < expiration)
        {
            if (auctionSlot[~sfAccount] == account)
                return auctionSlot[sfDiscountedFee];
            if (auctionSlot.isFieldPresent(sfAuthAccounts))
            {
                for (auto const& acct : auctionSlot.getFieldArray(sfAuthAccounts))
                {
                    if (acct[~sfAccount] == account)
                        return auctionSlot[sfDiscountedFee];
                }
            }
        }
    }
    return this->sleRef().at(sfTradingFee);
}

template <typename ViewT>
void
AMMEntry<ViewT>::initializeFeeAuctionVote(
    AccountID const& account,
    Asset const& lptAsset,
    std::uint16_t tfee)
    requires Base::kIsWritable
{
    auto const& rules = this->applyView().rules();
    // AMM creator gets the voting slot.
    STArray voteSlots;
    STObject voteEntry = STObject::makeInnerObject(sfVoteEntry);
    if (tfee != 0)
        voteEntry.setFieldU16(sfTradingFee, tfee);
    voteEntry.setFieldU32(sfVoteWeight, kVoteWeightScaleFactor);
    voteEntry.setAccountID(sfAccount, account);
    voteSlots.pushBack(voteEntry);
    this->sleRef().setFieldArray(sfVoteSlots, voteSlots);
    // AMM creator gets the auction slot for free.
    // AuctionSlot is created on AMMCreate and updated on AMMDeposit
    // when AMM is in an empty state
    if (!this->sleRef().isFieldPresent(sfAuctionSlot))
    {
        STObject auctionSlot = STObject::makeInnerObject(sfAuctionSlot);
        this->sleRef().set(std::move(auctionSlot));
    }
    STObject& auctionSlot = this->sleRef().peekFieldObject(sfAuctionSlot);
    auctionSlot.setAccountID(sfAccount, account);
    // current + sec in 24h
    auto const expiration = std::chrono::duration_cast<std::chrono::seconds>(
                                this->applyView().header().parentCloseTime.time_since_epoch())
                                .count() +
        kTotalTimeSlotSecs;
    auctionSlot.setFieldU32(sfExpiration, expiration);
    auctionSlot.setFieldAmount(sfPrice, STAmount{lptAsset, 0});
    // Set the fee
    if (tfee != 0)
    {
        this->sleRef().setFieldU16(sfTradingFee, tfee);
    }
    else if (this->sleRef().isFieldPresent(sfTradingFee))
    {
        this->sleRef().makeFieldAbsent(sfTradingFee);  // LCOV_EXCL_LINE
    }
    if (auto const dfee = tfee / kAuctionSlotDiscountedFeeFraction)
    {
        auctionSlot.setFieldU16(sfDiscountedFee, dfee);
    }
    else if (auctionSlot.isFieldPresent(sfDiscountedFee))
    {
        auctionSlot.makeFieldAbsent(sfDiscountedFee);  // LCOV_EXCL_LINE
    }
    // Clear stale auth accounts from any previous auction slot holder.
    if (rules.enabled(fixCleanup3_2_0) && auctionSlot.isFieldPresent(sfAuthAccounts))
        auctionSlot.makeFieldAbsent(sfAuthAccounts);
}

template <typename ViewT>
std::expected<bool, TER>
AMMEntry<ViewT>::verifyAndAdjustLPTokenBalance(STAmount const& lpTokens, AccountID const& account)
    requires Base::kIsWritable
{
    auto const res = isOnlyLiquidityProvider(this->applyView(), lpTokens.get<Issue>(), account);
    if (!res.has_value())
    {
        return std::unexpected<TER>(res.error());
    }

    if (res.value())
    {
        if (withinRelativeDistance(
                lpTokens, this->sleRef().getFieldAmount(sfLPTokenBalance), Number{1, -3}))
        {
            this->sleRef().setFieldAmount(sfLPTokenBalance, lpTokens);
            this->updateInView();
        }
        else
        {
            return std::unexpected<TER>(tecAMM_INVALID_TOKENS);  // LCOV_EXCL_LINE
        }
    }
    return true;
}

template <typename ViewT>
TER
AMMEntry<ViewT>::deleteAccount()
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();
    auto const ammAccountID = this->sleRef().at(sfAccount);
    auto const sleAMMRoot = view.peek(keylet::account(ammAccountID));
    if (!sleAMMRoot)
    {
        // LCOV_EXCL_START
        JLOG(j.error()) << "AMMEntry::deleteAccount: AMM account does not exist "
                        << to_string(ammAccountID);
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (auto const ter = deleteAMMTrustLines(view, ammAccountID, kMaxDeletableAmmTrustLines, j);
        !isTesSuccess(ter))
        return ter;

    // Delete AMM's MPTokens only if all trustlines are deleted. If trustlines
    // are not deleted then AMM can be re-created with Deposit and
    // AMM's MPToken(s) must exist.
    if (auto const ter = deleteAMMMPTokens(view, ammAccountID, j); !isTesSuccess(ter))
        return ter;

    auto const ownerDirKeylet = keylet::ownerDir(ammAccountID);
    if (!view.dirRemove(ownerDirKeylet, this->sleRef().at(sfOwnerNode), this->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.error()) << "AMMEntry::deleteAccount: failed to remove dir link";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }
    if (view.exists(ownerDirKeylet) && !view.emptyDirDelete(ownerDirKeylet))
    {
        // LCOV_EXCL_START
        JLOG(j.error()) << "AMMEntry::deleteAccount: cannot delete root dir node of "
                        << toBase58(ammAccountID);
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    this->eraseFromView();
    view.erase(sleAMMRoot);

    return tesSUCCESS;
}

template class AMMEntry<ReadView>;
template class AMMEntry<ApplyView>;

}  // namespace xrpl
