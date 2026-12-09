#include <xrpl/tx/paths/OfferStream.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/PermissionedDEXHelpers.h>
#include <xrpl/ledger/helpers/RippleStateHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/AmountConversions.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Concepts.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/IOUAmount.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTAmount.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/paths/detail/Steps.h>

#include <algorithm>
#include <expected>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace xrpl {

namespace {
bool
checkIssuers(ReadView const& view, Book const& book)
{
    auto const issuerExists = [](ReadView const& view, Asset const& asset) -> bool {
        auto const& issuer = asset.getIssuer();
        return isXRP(issuer) || view.exists(keylet::account(issuer));
    };
    return issuerExists(view, book.in) && issuerExists(view, book.out);
}

std::expected<std::optional<std::pair<Asset, Asset>>, TER>
lpTokenPoolAssets(ReadView const& view, Asset const& asset)
{
    if (!view.rules().enabled(fixCleanup3_5_0) || !asset.holds<Issue>() || isXRP(asset))
        return std::nullopt;
    return getLPTokenPoolAssets(view, asset.get<Issue>());
}
}  // namespace

template <StepAmount TIn, StepAmount TOut>
TOfferStreamBase<TIn, TOut>::TOfferStreamBase(
    ApplyView& view,
    ApplyView& cancelView,
    Book const& book,
    NetClock::time_point when,
    StepCounter& counter,
    beast::Journal journal)
    : j_(journal)
    , view_(view)
    , cancelView_(cancelView)
    , book_(book)
    , validBook_(checkIssuers(view, book))
    , lpTokenIn_(lpTokenPoolAssets(view, book.in))
    , lpTokenOut_(lpTokenPoolAssets(view, book.out))
    , expire_(when)
    , tip_(view, book_)
    , counter_(counter)
{
    XRPL_ASSERT(validBook_, "xrpl::TOfferStreamBase::TOfferStreamBase : valid book");
}

// Handle the case where a directory item with no corresponding ledger entry
// is found. This shouldn't happen but if it does we clean it up.
template <StepAmount TIn, StepAmount TOut>
void
TOfferStreamBase<TIn, TOut>::erase(ApplyView& view)
{
    // NIKB NOTE This should be using ApplyView::dirRemove, which would
    //           correctly remove the directory if its the last entry.
    //           Unfortunately this is a protocol breaking change.

    auto const p = view.peek(keylet::page(tip_.dir()));

    if (p == nullptr)
    {
        JLOG(j_.error()) << "Missing directory " << tip_.dir() << " for offer " << tip_.index();
        return;
    }

    auto v(p->getFieldV256(sfIndexes));
    auto const it(std::ranges::find(v, tip_.index()));

    if (it == v.end())
    {
        JLOG(j_.error()) << "Missing offer " << tip_.index() << " for directory " << tip_.dir();
        return;
    }

    v.erase(it);
    p->setFieldV256(sfIndexes, v);
    view.update(p);

    JLOG(j_.trace()) << "Missing offer " << tip_.index() << " removed from directory "
                     << tip_.dir();
}

template <StepAmount T>
static T
accountFundsHelper(
    ReadView const& view,
    AccountID const& id,
    T const& amtDefault,
    Asset const& asset,
    FreezeHandling freezeHandling,
    AuthHandling authHandling,
    beast::Journal j)
{
    if constexpr (std::is_same_v<T, IOUAmount>)
    {
        if (id == asset.getIssuer())
        {
            // self funded
            return amtDefault;
        }
    }
    else if constexpr (std::is_same_v<T, MPTAmount>)
    {
        if (id == asset.getIssuer())
        {
            return toAmount<T>(issuerFundsToSelfIssue(view, asset.get<MPTIssue>()));
        }
    }

    return toAmount<T>(accountHolds(view, id, asset, freezeHandling, authHandling, j));
}

template <StepAmount T>
static STAmount
offerOwnerFundsAs(
    ReadView const& view,
    AccountID const& owner,
    STAmount const& takerGets,
    beast::Journal j)
{
    return toSTAmount(
        accountFundsHelper(
            view,
            owner,
            toAmount<T>(takerGets),
            takerGets.asset(),
            FreezeHandling::ZeroIfFrozen,
            AuthHandling::ZeroIfUnauthorized,
            j),
        takerGets.asset());
}

STAmount
offerOwnerFunds(
    ReadView const& view,
    AccountID const& owner,
    STAmount const& takerGets,
    beast::Journal j)
{
    if (takerGets.holds<MPTIssue>())
        return offerOwnerFundsAs<MPTAmount>(view, owner, takerGets, j);
    if (takerGets.native())
        return offerOwnerFundsAs<XRPAmount>(view, owner, takerGets, j);
    return offerOwnerFundsAs<IOUAmount>(view, owner, takerGets, j);
}

template <StepAmount TIn, StepAmount TOut>
template <class TTakerPays, class TTakerGets>
    requires ValidTaker<TTakerPays, TTakerGets>
[[nodiscard]] bool
TOfferStreamBase<TIn, TOut>::shouldRmSmallIncreasedQOffer() const
{
    // Consider removing the offer if:
    //  o `TakerPays` is integral (because XRP/MPT have indivisible units) or
    //  o `TakerPays` and `TakerGets` are both IOU and `TakerPays`<`TakerGets`
    constexpr bool const kInIsIntegral = !std::is_same_v<TTakerPays, IOUAmount>;
    constexpr bool const kOutIsIntegral = !std::is_same_v<TTakerGets, IOUAmount>;

    if constexpr (!kInIsIntegral && kOutIsIntegral)
    {
        // If only `TakerGets` is integral, the worst this offer's quality can
        // change is to about 10^-81 `TakerPays` and 1 unit `TakerGets`. This
        // will be perfect quality for any realistic asset, so these
        // offers don't need this extra check.
        return false;
    }

    if (!ownerFunds_)
        return false;

    TAmounts<TTakerPays, TTakerGets> const ofrAmts{
        toAmount<TTakerPays>(offer_.amount().in),
        toAmount<TTakerGets>(offer_.amount().out),
    };

    if constexpr (!kInIsIntegral && !kOutIsIntegral)
    {
        if (Number(ofrAmts.in) >= Number(ofrAmts.out))
            return false;
    }

    TTakerGets const ownerFunds = toAmount<TTakerGets>(*ownerFunds_);

    auto const effectiveAmounts = [&] {
        // Issuer-owned IOU offers are self-funded without a limit. MPT issuer
        // offers are bounded by remaining issuance capacity, so they still need
        // to be clipped by ownerFunds.
        bool const issuerHasUnlimitedFunds = offer_.owner() == offer_.assetOut().getIssuer() &&
            offer_.assetOut().template holds<Issue>();
        if (!issuerHasUnlimitedFunds && ownerFunds < ofrAmts.out)
        {
            // adjust the amounts by owner funds.
            //
            // It turns out we can prevent order book blocking by rounding down
            // the ceil_out() result.
            return offer_.quality().ceilOutStrict(ofrAmts, ownerFunds, /* roundUp */ false);
        }
        return ofrAmts;
    }();

    // If either the effective in or out are zero then remove the offer.
    if (effectiveAmounts.in.signum() <= 0 || effectiveAmounts.out.signum() <= 0)
        return true;

    if (effectiveAmounts.in > TTakerPays::minPositiveAmount())
        return false;

    Quality const effectiveQuality{effectiveAmounts};
    return effectiveQuality < offer_.quality();
}

template <StepAmount TIn, StepAmount TOut>
bool
TOfferStreamBase<TIn, TOut>::step()
{
    // Modifying the order or logic of these
    // operations causes a protocol breaking change.

    if (!validBook_)
        return false;

    for (;;)
    {
        ownerFunds_ = std::nullopt;
        // BookTip::step deletes the current offer from the view before
        // advancing to the next (unless the ledger entry is missing).
        if (!tip_.step(j_))
            return false;

        if (!rawTipQuality_)
            rawTipQuality_ = tip_.quality();

        SLE::pointer const entry = tip_.entry();

        // If we exceed the maximum number of allowed steps, we're done.
        if (!counter_.step())
            return false;

        // Remove if missing
        if (!entry)
        {
            erase(view_);
            erase(cancelView_);
            continue;
        }

        // Remove if expired
        using D = NetClock::duration;
        using Tp = NetClock::time_point;
        if (entry->isFieldPresent(sfExpiration) && Tp{D{(*entry)[sfExpiration]}} <= expire_)
        {
            JLOG(j_.trace()) << "Removing expired offer " << entry->key();
            permRmOffer(entry->key());
            continue;
        }

        offer_ = TOffer<TIn, TOut>(entry, tip_.quality());

        auto const amount(offer_.amount());

        // Remove if either amount is zero
        if (amount.empty())
        {
            JLOG(j_.warn()) << "Removing bad offer " << entry->key();
            permRmOffer(entry->key());
            offer_ = TOffer<TIn, TOut>{};
            continue;
        }

        if (isDeepFrozen(view_, offer_.owner(), offer_.assetIn()))
        {
            JLOG(j_.trace()) << "Removing deep frozen unfunded offer " << entry->key();
            permRmOffer(entry->key());
            offer_ = TOffer<TIn, TOut>{};
            continue;
        }

        // With fixCleanup3_5_0, the owner of an LPToken offer must be
        // authorized for both pool assets of the AMM.
        // The owner may have placed the offer before the amendment or lost a
        // pool-asset authorization since. An unauthorized owner may neither
        // receive the LPToken nor give it, as with the funds of an unauthorized
        // IOU line.
        auto const lpTokenAuthorized = [&](auto const& poolAssets) {
            if (!poolAssets)
                return false;  // LCOV_EXCL_LINE
            return !*poolAssets ||
                isTesSuccess(checkLPTokenAuthorization(cancelView_, offer_.owner(), **poolAssets));
        };
        if (view_.rules().enabled(fixCleanup3_5_0) &&
            (!lpTokenAuthorized(lpTokenIn_) || !lpTokenAuthorized(lpTokenOut_)))
        {
            JLOG(j_.trace()) << "Removing offer of an owner not authorized for the "
                                "LPToken's pool assets "
                             << entry->key();
            permRmOffer(entry->key());
            offer_ = TOffer<TIn, TOut>{};
            continue;
        }

        // Post-fixCleanup3_4_0 defensive check: an offer indexed in a domain
        // book must claim that same domain. This can only happen if the book
        // directory is corrupt (i.e. a separate book indexing bug). An offer
        // with no sfDomainID at all is just as wrong here: the domain
        // membership check below is gated on that field being present, so
        // such an offer would otherwise be consumed from a domain book
        // without any credential check.
        if (view_.rules().enabled(fixCleanup3_4_0) && book_.domain.has_value() &&
            (!entry->isFieldPresent(sfDomainID) ||
             entry->getFieldH256(sfDomainID) != *book_.domain))
        {
            JLOG(j_.error()) << "Offer " << entry->key()
                             << " domain missing or does not match book domain";
            Throw<FlowException>(
                tecINTERNAL, "Offer domain missing or does not match book domain.");
        }

        // Pre-fixCleanup3_3_0: validate domain membership for any book.
        // Post-fixCleanup3_3_0: only validate when walking a domain book.
        // Hybrid offers carry sfDomainID but also participate in the open
        // book; expiry of the owner's domain credential should not evict
        // the offer from the open book.
        if ((!view_.rules().enabled(fixCleanup3_3_0) || book_.domain.has_value()) &&
            entry->isFieldPresent(sfDomainID) &&
            !permissioned_dex::offerInDomain(
                view_, entry->key(), entry->getFieldH256(sfDomainID), j_))
        {
            // A hybrid offer stays in the open book after its owner leaves
            // the domain.
            // Pre-fixCleanup3_6_0: a domain book walk removes the offer from
            // both books.
            // Post-fixCleanup3_6_0: a domain book walk removes it from the
            // domain book only.
            bool const removeHybridFromDomainBookOnly = view_.rules().enabled(fixCleanup3_6_0) &&
                book_.domain.has_value() && entry->isFlag(lsfHybrid);
            if (removeHybridFromDomainBookOnly && isTesSuccess(tip_.removeFromDomainBook()))
            {
                JLOG(j_.trace()) << "Moving offer no longer in domain to the open book "
                                 << entry->key();
                permMoveToOpenBook(entry->key());
                offer_ = TOffer<TIn, TOut>{};
                continue;
            }

            JLOG(j_.trace()) << "Removing offer no longer in domain " << entry->key();
            permRmOffer(entry->key());
            offer_ = TOffer<TIn, TOut>{};
            continue;
        }

        // Calculate owner funds
        ownerFunds_ = accountFundsHelper(
            view_,
            offer_.owner(),
            amount.out,
            offer_.assetOut(),
            FreezeHandling::ZeroIfFrozen,
            AuthHandling::ZeroIfUnauthorized,
            j_);

        // Check for unfunded offer
        if (*ownerFunds_ <= beast::kZero)
        {
            // If the owner's balance in the pristine view is the same,
            // we haven't modified the balance and therefore the
            // offer is "found unfunded" versus "became unfunded"
            if (ownerFundsUnchanged())
            {
                permRmOffer(entry->key());
                JLOG(j_.trace()) << "Removing unfunded offer " << entry->key();
            }
            else
            {
                JLOG(j_.trace()) << "Removing became unfunded offer " << entry->key();
            }
            offer_ = TOffer<TIn, TOut>{};
            // See comment at top of loop for how the offer is removed
            continue;
        }

        // Partially funded offers can be reduced before BookStep sees them.
        // If that strict reduction overflows under MPTokensV2, remove the
        // unusable offer instead of leaving it at the book tip.
        bool shouldRemoveSmallIncreasedQOffer = false;
        try
        {
            shouldRemoveSmallIncreasedQOffer = shouldRmSmallIncreasedQOffer<TIn, TOut>();
        }
        catch (std::overflow_error const&)
        {
            if (view_.rules().enabled(featureMPTokensV2))
            {
                SOMETIMES(
                    true,
                    "OfferStream::step removed MPT offer with overflowing "
                    "reduced quality");
                permRmOffer(entry->key());
                JLOG(j_.warn()) << "Removing offer with overflowing reduced quality "
                                << entry->key();
                offer_ = TOffer<TIn, TOut>{};
                continue;
            }
            // The strict reduction only throws std::overflow_error for a
            // crafted MPT offer, and MPT offers require featureMPTokensV2
            // (enforced at OfferCreate preflight). So the amendment is always
            // enabled here and this legacy re-throw is unreachable in practice.
            // LCOV_EXCL_START
            XRPL_ASSERT(
                view_.rules().enabled(featureMPTokensV2),
                "xrpl::TOfferStreamBase::step : overflow implies MPTokensV2");
            throw;
            // LCOV_EXCL_STOP
        }

        if (shouldRemoveSmallIncreasedQOffer)
        {
            if (ownerFundsUnchanged())
            {
                permRmOffer(entry->key());
                JLOG(j_.trace()) << "Removing tiny offer due to reduced quality " << entry->key();
            }
            else
            {
                JLOG(j_.trace()) << "Removing tiny offer that became tiny due "
                                    "to reduced quality "
                                 << entry->key();
            }
            offer_ = TOffer<TIn, TOut>{};
            // See comment at top of loop for how the offer is removed
            continue;
        }

        break;
    }

    return true;
}

template <StepAmount TIn, StepAmount TOut>
bool
TOfferStreamBase<TIn, TOut>::ownerFundsUnchanged() const
{
    return ownerFunds_ ==
        accountFundsHelper(
               cancelView_,
               offer_.owner(),
               offer_.amount().out,
               offer_.assetOut(),
               FreezeHandling::ZeroIfFrozen,
               AuthHandling::ZeroIfUnauthorized,
               j_);
}

template <StepAmount TIn, StepAmount TOut>
void
FlowOfferStream<TIn, TOut>::permRmOffer(UInt256 const& offerIndex)
{
    permToRemove_.insert(offerIndex);
}

template <StepAmount TIn, StepAmount TOut>
void
FlowOfferStream<TIn, TOut>::permMoveToOpenBook(UInt256 const& offerIndex)
{
    permToOpenBook_.insert(offerIndex);
}

template class FlowOfferStream<IOUAmount, IOUAmount>;
template class FlowOfferStream<XRPAmount, IOUAmount>;
template class FlowOfferStream<IOUAmount, XRPAmount>;
template class FlowOfferStream<MPTAmount, MPTAmount>;
template class FlowOfferStream<XRPAmount, MPTAmount>;
template class FlowOfferStream<MPTAmount, XRPAmount>;
template class FlowOfferStream<IOUAmount, MPTAmount>;
template class FlowOfferStream<MPTAmount, IOUAmount>;

template class TOfferStreamBase<IOUAmount, IOUAmount>;
template class TOfferStreamBase<XRPAmount, IOUAmount>;
template class TOfferStreamBase<IOUAmount, XRPAmount>;
template class TOfferStreamBase<MPTAmount, MPTAmount>;
template class TOfferStreamBase<XRPAmount, MPTAmount>;
template class TOfferStreamBase<MPTAmount, XRPAmount>;
template class TOfferStreamBase<IOUAmount, MPTAmount>;
template class TOfferStreamBase<MPTAmount, IOUAmount>;
}  // namespace xrpl
