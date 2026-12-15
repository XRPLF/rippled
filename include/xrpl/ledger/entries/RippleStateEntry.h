#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
class RippleStateEntry : public SLEBase<ViewT, ltRIPPLE_STATE>
{
public:
    using Base = SLEBase<ViewT, ltRIPPLE_STATE>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit RippleStateEntry(
        AccountID const& id0,
        AccountID const& id1,
        Currency const& currency,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::trustLine(id0, id1, currency), view, j)
    {
    }

    explicit RippleStateEntry(
        AccountID const& id,
        Issue const& issue,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::trustLine(id, issue), view, j)
    {
    }

    /**
     * Returns the limit that @p account sets on this line for IOUs issued
     * by @p issuer. The issuer of the result is @p account.
     *
     * @param account the account whose limit is returned.
     * @param issuer the account on the other side of the line.
     * @return the limit @p account sets on this line.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] STAmount
    creditLimit(AccountID const& account, AccountID const& issuer) const
    {
        STAmount result = this->sleRef().at(account < issuer ? sfLowLimit : sfHighLimit);
        result.get<Issue>().account = account;
        return result;
    }

    /**
     * Returns the amount of IOUs issued by @p issuer that @p account holds
     * on this line. The issuer of the result is @p account.
     *
     * @param account the account whose balance is returned.
     * @param issuer the account on the other side of the line.
     * @return the balance @p account holds on this line.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] STAmount
    creditBalance(AccountID const& account, AccountID const& issuer) const
    {
        STAmount result = this->sleRef().at(sfBalance);
        if (account < issuer)
            result.negate();
        result.get<Issue>().account = account;
        return result;
    }

    /**
     * Returns true if @p issuer froze this line for @p account.
     *
     * @param account the account whose side of the line is checked.
     * @param issuer the account on the other side of the line.
     * @return true if @p issuer froze this line for @p account.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] bool
    isIndividualFrozen(AccountID const& account, AccountID const& issuer) const
    {
        return this->sleRef().isFlag((issuer > account) ? lsfHighFreeze : lsfLowFreeze);
    }

    /**
     * Returns true if either side deep-froze this line.
     *
     * @return true if either side deep-froze this line.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] bool
    isDeepFrozen() const
    {
        return this->sleRef().isFlag(lsfHighDeepFreeze) || this->sleRef().isFlag(lsfLowDeepFreeze);
    }

    /**
     * Returns true if @p issuer authorized @p account on this line.
     *
     * @note This checks only the line's auth flag. Whether the issuer
     * requires authorization (lsfRequireAuth) is on the issuer AccountRoot;
     * see requireAuth().
     *
     * @param account the account whose authorization is checked.
     * @param issuer the account on the other side of the line.
     * @return true if @p issuer authorized @p account on this line.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] bool
    isAuthorized(AccountID const& account, AccountID const& issuer) const
    {
        return this->sleRef().isFlag((account > issuer) ? lsfLowAuth : lsfHighAuth);
    }

    /**
     * Removes this line from the owner directories of @p lowAccount and
     * @p highAccount, clears both sponsors, and erases it. Does not change
     * the owner counts or the reserve flags.
     *
     * @param lowAccount the account on the low side of the line.
     * @param highAccount the account on the high side of the line.
     * @param eraseMode whether the erase is persistent, so that it survives
     * the reset of a transaction that ends in a tec result.
     * @return tesSUCCESS, or tefBAD_LEDGER if a directory removal fails.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] TER
    removeFromLedger(
        AccountID const& lowAccount,
        AccountID const& highAccount,
        EraseMode eraseMode = EraseMode::Normal)
        requires Base::kIsWritable;

    /**
     * Creates a trust line. This can set an initial balance.
     *
     * @param view the view to apply the trust line creation to.
     * @param bSrcHigh true if the source account is the high side of the
     * line.
     * @param uSrcAccountID the account the balance and limit are set from.
     * @param uDstAccountID the other account on the line.
     * @param uIndex the ledger index of the new ripple state entry.
     * @param sleAccount the account being set (the high or low side,
     * depending on bSrcHigh and the limit's issuer).
     * @param bAuth whether to authorize the account.
     * @param bNoRipple whether to disable rippling through the account being
     * set.
     * @param bFreeze whether the account being set cannot have funds leave.
     * @param bDeepFreeze whether the account being set can neither send nor
     * receive funds.
     * @param saBalance the balance of the account being set; the issuer
     * should be noAccount().
     * @param saLimit the limit for the account being set; the issuer should
     * be the account being set.
     * @param uQualityIn the inbound quality for the account being set, or 0
     * to leave it unset.
     * @param uQualityOut the outbound quality for the account being set, or
     * 0 to leave it unset.
     * @param sponsorSle the sponsor to charge the new line's reserve to, if
     * any.
     * @param j the journal to log to.
     * @return tesSUCCESS, tecDIR_FULL if either owner directory is full,
     * tefINTERNAL if @p sleAccount is null, tecNO_TARGET if the peer account
     * does not exist, or tecINTERNAL if the line would be to self and the
     * lending protocol is enabled.
     */
    [[nodiscard]] static TER
    create(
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
        requires Base::kIsWritable;

    /**
     * Removes this line if @p account holds no balance on it. Clears the
     * reserve flag and sponsor of each side that has a reserve, decreases
     * that side's owner count, and then calls removeFromLedger(). The
     * balance check is skipped when @p account is @p issuer.
     *
     * @param account the account whose balance is checked.
     * @param issuer the account on the other side of the line.
     * @return tesSUCCESS if the line is removed. tecHAS_OBLIGATIONS if
     * @p account holds a non-zero balance and is not @p issuer. tecINTERNAL
     * if an account on the line does not exist. tefBAD_LEDGER if a
     * directory removal fails.
     *
     * @throws std::logic_error if this entry does not exist.
     */
    [[nodiscard]] TER
    removeIfEmpty(AccountID const& account, AccountID const& issuer)
        requires Base::kIsWritable;
};

using RippleStateEntryR = RippleStateEntry<ReadView>;
using RippleStateEntryW = RippleStateEntry<ApplyView>;

}  // namespace xrpl
