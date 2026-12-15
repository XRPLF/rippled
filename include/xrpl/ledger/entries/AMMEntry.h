#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <tuple>

namespace xrpl {

template <typename ViewT>
class AMMEntry : public SLEBase<ViewT, ltAMM>
{
public:
    using Base = SLEBase<ViewT, ltAMM>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit AMMEntry(
        Asset const& issue1,
        Asset const& issue2,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::amm(issue1, issue2), view, j)
    {
    }

    explicit AMMEntry(
        UInt256 const& ammID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::amm(ammID), view, j)
    {
    }

    /**
     * Get the AMM pool and LP token balances. If both optAsset1 and optAsset2
     * are set, they are used as the AMM token pair assets. Otherwise the
     * missing assets are read from this AMM.
     *
     * @param optAsset1 The first asset, or nullopt to use this AMM's assets.
     * @param optAsset2 The second asset, or nullopt to use this AMM's assets.
     * @param freezeHandling Whether a frozen balance is reported as zero.
     * @param authHandling Whether an unauthorized MPT balance is reported as
     *        zero.
     * @return The balances of both pool assets and the LP token balance, or
     *         tecAMM_INVALID_TOKENS if the given assets do not match this AMM.
     */
    [[nodiscard]] std::expected<std::tuple<STAmount, STAmount, STAmount>, TER>
    holds(
        std::optional<Asset> const& optAsset1,
        std::optional<Asset> const& optAsset2,
        FreezeHandling freezeHandling,
        AuthHandling authHandling) const;

    /**
     * Get the LP token balance that lpAccount holds in this AMM.
     *
     * @param lpAccount The liquidity provider account.
     * @return The LP token balance of lpAccount. Zero if there is no trust
     *         line or the trust line is frozen.
     */
    [[nodiscard]] STAmount
    lpHolds(AccountID const& lpAccount) const;

    /**
     * Get the trading fee for account. The fee is discounted if account is
     * the auction slot owner or one of the slot's authorized accounts.
     *
     * @param account The account that trades against the AMM.
     * @return The trading fee in tenths of a basis point (1000 = 1%).
     */
    [[nodiscard]] std::uint16_t
    tradingFee(AccountID const& account) const;

    /**
     * Initialize the auction and voting slots and set the trading and
     * discounted fees. The caller must still insert or update this entry in
     * the view.
     *
     * @param account The account that gets the first vote slot and the
     *        auction slot.
     * @param lptAsset The LP token asset of the AMM.
     * @param tfee The trading fee in tenths of a basis point (1000 = 1%).
     */
    void
    initializeFeeAuctionVote(AccountID const& account, Asset const& lptAsset, std::uint16_t tfee)
        requires Base::kIsWritable;

    /**
     * Due to rounding, the LPTokenBalance of the last LP might not match the
     * LP's trustline balance. If account is the only LP and lpTokens is
     * within the tolerance, set LPTokenBalance to lpTokens.
     *
     * @param lpTokens The LP token balance of account.
     * @param account The liquidity provider account.
     * @return true on success. Otherwise the error from
     *         isOnlyLiquidityProvider, or tecAMM_INVALID_TOKENS if account is
     *         the only liquidity provider and lpTokens is not within the
     *         tolerance of LPTokenBalance.
     */
    [[nodiscard]] std::expected<bool, TER>
    verifyAndAdjustLPTokenBalance(STAmount const& lpTokens, AccountID const& account)
        requires Base::kIsWritable;

    /**
     * Delete the AMM account's trust lines. If all of them are deleted, also
     * delete the AMM account's MPTokens, this entry, and the AMM account.
     *
     * @return tesSUCCESS if everything is deleted. tecINCOMPLETE if trust
     *         lines remain; this entry and the AMM account then still exist.
     *         tecINTERNAL on an unexpected ledger state.
     *
     * @throws If this entry is empty. Callers must check that it holds an
     *         entry first.
     */
    [[nodiscard]] TER
    deleteAccount()
        requires Base::kIsWritable;
};

using AMMEntryR = AMMEntry<ReadView>;
using AMMEntryW = AMMEntry<ApplyView>;

}  // namespace xrpl
