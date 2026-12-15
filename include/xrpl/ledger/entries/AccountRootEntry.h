#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <expected>
#include <optional>

namespace xrpl {

/**
 * A signed change to the owner count and the account count of an account,
 * applied before a reserve is calculated.
 */
struct ReserveAdjustment
{
    std::int32_t ownerCountDelta = 0;
    std::int32_t accountCountDelta = 0;
};

template <typename ViewT>
class AccountRootEntry : public SLEBase<ViewT, ltACCOUNT_ROOT>
{
public:
    using Base = SLEBase<ViewT, ltACCOUNT_ROOT>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit AccountRootEntry(
        AccountID const& id,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::account(id), view, j)
    {
    }

    /**
     * Returns the account reserve, in drops.
     *
     * The reserve is calculated as:
     * (ownerCount + "sponsoring object count" - "sponsored object count" +
     * adj.ownerCountDelta) * increment + (1 if not sponsored account + sponsoringAccountCount +
     * adj.accountCountDelta) * "reserve base"
     *
     * @param adj Adjustment to the owner/account count (default: 0/0). Positive to add, negative
     * to subtract.
     * @return The account reserve amount in drops
     * @throws std::logic_error if this entry does not exist. The member also fails an assertion
     * first.
     */
    [[nodiscard]] XRPAmount
    reserve(ReserveAdjustment adj = {}) const;

    /**
     * Returns the number of objects for which this account pays the reserve (the owner count),
     * adjusted by ownerCountAdj. Objects that the account sponsors are added, and objects that
     * another account sponsors for it are subtracted. The result is clamped to the range of
     * std::uint32_t.
     *
     * @param ownerCountAdj Adjustment to the owner count (default: 0). Positive to add, negative
     * to subtract.
     * @return The adjusted owner count
     * @throws std::logic_error if this entry does not exist. The member also fails an assertion
     * first.
     */
    [[nodiscard]] std::uint32_t
    ownerCount(std::int32_t ownerCountAdj = 0) const;

    /**
     * Check if this account has sufficient reserve.
     *
     * @param ctx The apply-view context (view + tx)
     * @param accBalance The account's balance
     * @param sponsor The sponsor's ledger entry, or nullptr if the account pays its own reserve
     * @param adj Adjustment to the owner/account count. Positive to add, negative to subtract.
     * @param insufReserveCode The transaction result code to return if the reserve is
     * insufficient (default: tecINSUFFICIENT_RESERVE).
     * @return tesSUCCESS if the reserve is sufficient. insufReserveCode if the balance of the
     * account (or of its sponsor) does not cover the reserve, or if the sponsorship object has too
     * few remaining owner counts. tefINTERNAL if this entry does not exist.
     * @note A reserve-sponsored transaction that has neither a sponsor signature nor a sponsorship
     * object triggers UNREACHABLE and returns tecINTERNAL.
     * @note ctx.view must be the view of this entry, and of the sponsor entry if there is one.
     * @throws std::logic_error if the sponsor entry does not exist.
     */
    [[nodiscard]] TER
    checkReserve(
        ApplyViewContext ctx,
        XRPAmount accBalance,
        AccountRootEntry<ApplyView> const* sponsor,
        ReserveAdjustment adj,
        TER insufReserveCode = tecINSUFFICIENT_RESERVE) const;

    /**
     * Check if this account has sufficient reserve, deriving the sponsor internally.
     *
     * Equivalent to the overload above, but resolves the sponsor via
     * getEffectiveTxReserveSponsor(ctx, *this) instead of taking it explicitly. Use this
     * in the common case where the sponsor is simply the transaction's reserve
     * sponsor for this account. Callers that must force the account's-own-reserve branch
     * (passing a null sponsor) or supply a different sponsor should use the
     * explicit overload above.
     *
     * @param ctx The apply-view context (view + tx)
     * @param accBalance The account's balance
     * @param adj Reserve adjustments (owner/account count deltas)
     * @return The result of the explicit overload, or the error from
     * getEffectiveTxReserveSponsor if the sponsor cannot be resolved.
     */
    [[nodiscard]] TER
    checkReserve(ApplyViewContext ctx, XRPAmount accBalance, ReserveAdjustment adj) const;

    /**
     * Returns true if and only if this entry is a pseudo-account of any kind
     * (i.e. carries at least one field flagged with SField::kSmdPseudoAccount).
     *
     * Returns false if the entry:
     * - is NOT a pseudo-account OR
     * - does not exist
     *
     * @return true if and only if this entry is a pseudo-account of any kind.
     */
    [[nodiscard]] bool
    isPseudoAccount() const;

    /**
     * Calculate the liquid XRP balance of this account.
     *
     * This is the amount of XRP that the holder is able to freely spend. It
     * subtracts reserve requirements. Returns zero if the entry does not exist.
     *
     * ownerCountAdj adjusts the owner count in case the caller calculates
     * before ledger entries are added or removed. Positive to add, negative
     * to subtract.
     *
     * The member logs to the journal of this entry. An entry that has no journal logs nothing.
     *
     * @param ownerCountAdj Positive to add to count, negative to reduce count
     * @return The liquid XRP amount available to the account, or zero if this entry does not
     * exist.
     */
    [[nodiscard]] XRPAmount
    xrpLiquid(std::int32_t ownerCountAdj) const;

    /**
     * Returns true if this account has the global freeze flag set.
     *
     * @return true if this account exists and has the global freeze flag set, false otherwise.
     */
    [[nodiscard]] bool
    isGlobalFrozen() const
    {
        return this->exists() && this->sleRef().isFlag(lsfGlobalFreeze);
    }

    /**
     * Returns this account's IOU transfer fee as Rate, or kParityRate if it
     * sets none. Rate specifies the fee as fractions of 1 billion. For
     * example, 1% transfer rate is represented as 1,010,000,000.
     *
     * @return This account's IOU transfer fee, or kParityRate if it sets none or if this entry
     * does not exist.
     */
    [[nodiscard]] Rate
    transferRate() const
    {
        if (!this->exists())
            return kParityRate;
        if (auto const rate = this->sleRef().at(~sfTransferRate))
            return Rate{*rate};
        return kParityRate;
    }

    /**
     * Checks the destination and tag.
     *
     * - Checks that the entry exists.
     * - If the entry requires a destination tag, checks that there is a tag.
     *
     * @param hasDestinationTag Whether the transaction supplies a destination tag.
     * @return tecNO_DST if the entry does not exist; tecDST_TAG_NEEDED if the
     *         entry requires a destination tag and hasDestinationTag is false;
     *         tesSUCCESS otherwise.
     */
    [[nodiscard]] TER
    checkDestinationAndTag(bool hasDestinationTag) const
    {
        if (!this->exists())
            return tecNO_DST;

        // The tag is basically account-specific information we don't
        // understand, but we can require someone to fill it in.
        if (this->sleRef().isFlag(lsfRequireDestTag) && !hasDestinationTag)
            return tecDST_TAG_NEEDED;  // Cannot send without a tag.

        return tesSUCCESS;
    }

    /**
     * Increase owner-count fields when the caller supplies the sponsor.
     *
     * This helper does not create a ledger object. It updates reserve accounting
     * after the caller has created/updated an object.
     * If sponsor is provided, this also adjusts the account's sponsored count
     * and the sponsor's sponsoring count.
     *
     * The member uses the view and the journal of this entry. If this entry does not exist, it
     * fails an assertion and then does nothing.
     *
     * @param count Amount to add to the owner count
     * @param sponsor The sponsor's ledger entry, or nullptr if unsponsored. It must be an entry
     * over the view of this entry.
     * @note Fails an assertion, and then does nothing, if count is zero or does not fit in
     * std::int32_t.
     */
    void
    increaseOwnerCount(std::uint32_t count, AccountRootEntry<ApplyView>* sponsor = nullptr)
        requires Base::kIsWritable;

    /**
     * Increase owner-count fields, deriving the tx reserve sponsor internally.
     *
     * Equivalent to the overload above, but resolves the sponsor via
     * getEffectiveTxReserveSponsor(ctx, *this) instead of taking it explicitly. Use
     * this when the sponsor is the transaction's reserve sponsor for this account
     * (the common create path). Deletion paths, which derive the sponsor from an
     * object's sfSponsor field, should keep using the explicit overload.
     *
     * The member uses the view and the journal of this entry, and ctx.view must be that view. If
     * this entry does not exist, it fails an assertion and then does nothing.
     *
     * @param ctx The apply-view context (view + tx)
     * @param count Amount to add to the owner count
     * @note The sponsor is validated by checkReserve before any owner count changes, so a sponsor
     * that cannot be loaded fails an assertion and is treated as unsponsored.
     */
    void
    increaseOwnerCount(ApplyViewContext ctx, std::uint32_t count)
        requires Base::kIsWritable;

    /**
     * Decrease owner-count fields when the caller supplies the sponsor.
     *
     * This helper does not delete a ledger object. It updates reserve accounting
     * after the caller has removed an owner-counted reserve, or for special
     * owner-count changes whose sponsor cannot be derived from an object's
     * sfSponsor field.
     *
     * The member uses the view and the journal of this entry. If this entry does not exist, it
     * fails an assertion and then does nothing.
     *
     * @param count Amount to remove from the owner count
     * @param sponsor The sponsor's ledger entry, or nullptr if unsponsored. It must be an entry
     * over the view of this entry.
     * @note Fails an assertion, and then does nothing, if count is zero or does not fit in
     * std::int32_t.
     */
    void
    decreaseOwnerCount(std::uint32_t count, AccountRootEntry<ApplyView>* sponsor = nullptr)
        requires Base::kIsWritable;

    /**
     * Create a pseudo-account, storing pseudoOwnerKey into ownerField.
     *
     * @param view The ledger view to create the pseudo-account in
     * @param pseudoOwnerKey The key of the object that owns the pseudo-account,
     *                       stored into ownerField
     * @param ownerField The field linking the pseudo-account to its owner. It must be a field that
     *                   carries the SField::kSmdPseudoAccount flag.
     * @param j The journal that the returned entry logs to
     * @return The newly created pseudo-account, or tecDUPLICATE if every candidate address that
     *         pseudoAccountAddress() derives for pseudoOwnerKey is already in use
     * @note The caller must check the necessary amendments before using a field.
     *       createPseudoAccount does **not** check them.
     */
    [[nodiscard]] static std::expected<AccountRootEntry<ApplyView>, TER>
    createPseudoAccount(
        ApplyView& view,
        UInt256 const& pseudoOwnerKey,
        SField const& ownerField,
        beast::Journal j)
        requires Base::kIsWritable;

private:
    /**
     * Apply a signed change to the owner-count fields, with the reserve hooks.
     *
     * Shared by increaseOwnerCount and decreaseOwnerCount.
     *
     * @param sponsor The sponsor's ledger entry, or nullptr if unsponsored
     * @param adjustment Positive to add to the owner count, negative to subtract
     */
    void
    adjustOwnerCountSigned(AccountRootEntry<ApplyView>* sponsor, std::int32_t adjustment)
        requires Base::kIsWritable;
};

using AccountRootEntryR = AccountRootEntry<ReadView>;
using AccountRootEntryW = AccountRootEntry<ApplyView>;

}  // namespace xrpl
