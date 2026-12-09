#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Concepts.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/tx/paths/BookTip.h>
#include <xrpl/tx/paths/Offer.h>

#include <boost/container/flat_set.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <utility>

namespace xrpl {

/**
 * The funds the owner of an offer has to deliver the offer's TakerGets, as
 * TOfferStreamBase::step() computes them when it decides whether the offer
 * is funded.
 */
[[nodiscard]] STAmount
offerOwnerFunds(
    ReadView const& view,
    AccountID const& owner,
    STAmount const& takerGets,
    beast::Journal j);

template <StepAmount TIn, StepAmount TOut>
class TOfferStreamBase
{
public:
    class StepCounter
    {
    private:
        std::uint32_t const limit_;
        std::uint32_t count_{0};
        beast::Journal j_;

    public:
        StepCounter(std::uint32_t limit, beast::Journal j) : limit_(limit), j_(j)
        {
        }

        bool
        step()
        {
            if (count_ >= limit_)
            {
                JLOG(j_.debug()) << "Exceeded " << limit_ << " step limit.";
                return false;
            }
            count_++;
            return true;
        }
        [[nodiscard]] std::uint32_t
        count() const
        {
            return count_;
        }
    };

protected:
    beast::Journal const j_;
    ApplyView& view_;
    ApplyView& cancelView_;
    Book book_;
    bool validBook_;
    // The pool assets of each side of the book that is an AMM's LPToken,
    // resolved once so that each offer only checks its owner's authorization.
    std::expected<std::optional<std::pair<Asset, Asset>>, TER> const lpTokenIn_;
    std::expected<std::optional<std::pair<Asset, Asset>>, TER> const lpTokenOut_;
    NetClock::time_point const expire_;
    BookTip tip_;
    TOffer<TIn, TOut> offer_;
    std::optional<TOut> ownerFunds_;
    StepCounter& counter_;
    // Quality of the first directory entry stepped over, whether or not that
    // entry was a usable offer. It is the raw book tip, which is also what
    // strand ranking reads.
    std::optional<Quality> rawTipQuality_;

    void
    erase(ApplyView& view);

    virtual void
    permRmOffer(UInt256 const& offerIndex) = 0;

    virtual void
    permMoveToOpenBook(UInt256 const& offerIndex) = 0;

    template <class TTakerPays, class TTakerGets>
        requires ValidTaker<TTakerPays, TTakerGets>
    [[nodiscard]] bool
    shouldRmSmallIncreasedQOffer() const;

public:
    TOfferStreamBase(
        ApplyView& view,
        ApplyView& cancelView,
        Book const& book,
        NetClock::time_point when,
        StepCounter& counter,
        beast::Journal journal);

    virtual ~TOfferStreamBase() = default;

    /**
     * Returns the offer at the tip of the order book.
     * Offers are always presented in decreasing quality.
     * Only valid if step() returned `true`.
     */
    [[nodiscard]] TOffer<TIn, TOut>&
    tip() const
    {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        return const_cast<TOfferStreamBase*>(this)->offer_;
    }

    /**
     * Advance to the next valid offer.
     * This automatically removes:
     *     - Offers with missing ledger entries
     *     - Offers found unfunded
     *     - expired offers
     * @return `true` if there is a valid offer.
     */
    bool
    step();

    [[nodiscard]] TOut
    ownerFunds() const
    {
        return *ownerFunds_;  // NOLINT(bugprone-unchecked-optional-access) always set after step()
                              // is called
    }

    /**
     * Whether the owner of the tip offer has the same funds in the cancel
     * view, that is, the caller has not changed them.
     * For a caller, only valid if step() returned `true`. step() uses it
     * once it has read the owner's funds for the offer.
     */
    [[nodiscard]] bool
    ownerFundsUnchanged() const;

    /**
     * Quality of the first directory entry stepped over, usable offer or
     * not. Unset until step() is called or if the book is empty.
     */
    [[nodiscard]] std::optional<Quality> const&
    rawTipQuality() const
    {
        return rawTipQuality_;
    }
};

/**
 * Presents and consumes the offers in an order book.
 *
 * The `view_' ` `ApplyView` accumulates changes to the ledger.
 * The `cancelView_` is used to determine if an offer is found
 * unfunded or became unfunded.
 * The `permToRemove` collection identifies offers that should be
 * removed even if the strand associated with this OfferStream
 * is not applied.
 *
 * Certain invalid offers are added to the `permToRemove` collection:
 * - Offers with missing ledger entries
 * - Offers that expired
 * - Offers found unfunded:
 * An offer is found unfunded when the corresponding balance is zero
 * and the caller has not modified the balance. This is accomplished
 * by also looking up the balance in the cancel view.
 *
 * The `permToOpenBook` collection identifies hybrid offers that a domain
 * book walk removed from the domain book because their owner left the
 * domain. Like the offers in `permToRemove`, they are removed from the
 * domain book even if the strand is not applied, and they stay in the
 * open book.
 */
template <StepAmount TIn, StepAmount TOut>
class FlowOfferStream : public TOfferStreamBase<TIn, TOut>
{
private:
    boost::container::flat_set<UInt256> permToRemove_;
    boost::container::flat_set<UInt256> permToOpenBook_;

public:
    using TOfferStreamBase<TIn, TOut>::TOfferStreamBase;

    // The following interface allows offer crossing to permanently
    // remove self crossed offers.  The motivation is somewhat
    // unintuitive.  See the discussion in the comments for
    // BookOfferCrossingStep::limitSelfCrossQuality().
    void
    permRmOffer(UInt256 const& offerIndex) override;

    [[nodiscard]] boost::container::flat_set<UInt256> const&
    permToRemove() const
    {
        return permToRemove_;
    }

    void
    permMoveToOpenBook(UInt256 const& offerIndex) override;

    [[nodiscard]] boost::container::flat_set<UInt256> const&
    permToOpenBook() const
    {
        return permToOpenBook_;
    }

    /**
     * Whether the stream took any offer it stepped over out of this book,
     * by removing it or by moving it to the open book.
     */
    [[nodiscard]] bool
    tookOffersOutOfBook() const
    {
        return !permToRemove_.empty() || !permToOpenBook_.empty();
    }
};
}  // namespace xrpl
