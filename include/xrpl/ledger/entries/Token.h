#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/RippleStateHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/AmountConversions.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/IOUAmount.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/MPTAmount.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <concepts>
#include <memory>
#include <type_traits>
#include <variant>

namespace xrpl {

/**
 * Options for Token::transfer. Replaces the trailing parameters of
 * accountSend. An option that does not apply to a token type is ignored:
 * allowOverflow only affects MPTs, and waiveFee has no effect on XRP.
 */
struct TransferOptions
{
    /**
     * Sponsor of any holding the transfer creates.
     */
    std::shared_ptr<SLE> sponsorSle = {};
    /**
     * Skip the issuer's transfer fee.
     */
    WaiveTransferFee waiveFee = WaiveTransferFee::No;
    /**
     * Allow the transfer to push an MPT's OutstandingAmount past its maximum.
     */
    AllowMPTOverflow allowOverflow = AllowMPTOverflow::No;
};

/**
 * XRP as a token. XRP is never frozen, never needs authorization and always
 * transfers. Every method has the same signature as on IOUToken and MPTToken.
 */
class XRPToken
{
public:
    using AmountType = XRPAmount;

    explicit XRPToken(ReadView const& view) : view_(view)
    {
    }

    [[nodiscard]] Asset
    asset() const
    {
        return xrpIssue();
    }

    [[nodiscard]] bool
    isGlobalFrozen() const
    {
        return false;
    }

    [[nodiscard]] bool
    isFrozen(AccountID const&) const
    {
        return false;
    }

    [[nodiscard]] bool
    isDeepFrozen(AccountID const&) const
    {
        return false;
    }

    [[nodiscard]] TER
    requireAuth(AccountID const&, AuthType = AuthType::Legacy) const
    {
        return tesSUCCESS;
    }

    [[nodiscard]] TER
    canTransfer(AccountID const&, AccountID const&, WaiveMPTCanTransfer = WaiveMPTCanTransfer::No)
        const
    {
        return tesSUCCESS;
    }

    [[nodiscard]] Rate
    transferRate() const
    {
        return kParityRate;
    }

    /**

     * XRP the account can spend, which excludes its reserve.

     */
    [[nodiscard]] XRPAmount
    holds(
        AccountID const& account,
        FreezeHandling freezeHandling = FreezeHandling::ZeroIfFrozen,
        AuthHandling = AuthHandling::ZeroIfUnauthorized,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()}) const
    {
        return toAmount<XRPAmount>(accountHolds(view_, account, xrpIssue(), freezeHandling, j));
    }

    [[nodiscard]] bool
    holdingExists(AccountID const& account) const
    {
        return xrpl::holdingExists(view_, account, asset());
    }

    [[nodiscard]] TER
    transfer(
        ApplyView& view,
        AccountID const& from,
        AccountID const& to,
        AmountType const& amount,
        beast::Journal j,
        TransferOptions const& options = {}) const
    {
        return accountSend(
            view,
            from,
            to,
            toSTAmount(amount),
            j,
            options.sponsorSle,
            options.waiveFee,
            options.allowOverflow);
    }

private:
    ReadView const& view_;
};

/**

 * An issued currency: a trust line between a holder and the issuer.

 */
class IOUToken
{
public:
    using AmountType = IOUAmount;

    IOUToken(ReadView const& view, Issue const& issue) : view_(view), issue_(issue)
    {
    }

    [[nodiscard]] Asset
    asset() const
    {
        return issue_;
    }

    [[nodiscard]] bool
    isGlobalFrozen() const
    {
        return xrpl::isGlobalFrozen(view_, issue_.account);
    }

    [[nodiscard]] bool
    isFrozen(AccountID const& account) const
    {
        return xrpl::isFrozen(view_, account, issue_);
    }

    [[nodiscard]] bool
    isDeepFrozen(AccountID const& account) const
    {
        return xrpl::isDeepFrozen(view_, account, issue_);
    }

    [[nodiscard]] TER
    requireAuth(AccountID const& account, AuthType authType = AuthType::Legacy) const
    {
        return xrpl::requireAuth(view_, issue_, account, authType);
    }

    /**

     * waive is ignored: it only applies to MPTs.

     */
    [[nodiscard]] TER
    canTransfer(
        AccountID const& from,
        AccountID const& to,
        WaiveMPTCanTransfer /*waive*/ = WaiveMPTCanTransfer::No) const
    {
        return xrpl::canTransfer(view_, issue_, from, to);
    }

    [[nodiscard]] Rate
    transferRate() const
    {
        return xrpl::transferRate(view_, asset());
    }

    /**

     * authHandling is ignored: it only applies to MPTs.

     */
    [[nodiscard]] IOUAmount
    holds(
        AccountID const& account,
        FreezeHandling freezeHandling = FreezeHandling::ZeroIfFrozen,
        AuthHandling = AuthHandling::ZeroIfUnauthorized,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()}) const
    {
        return toAmount<IOUAmount>(accountHolds(view_, account, issue_, freezeHandling, j));
    }

    [[nodiscard]] bool
    holdingExists(AccountID const& account) const
    {
        return xrpl::holdingExists(view_, account, asset());
    }

    [[nodiscard]] TER
    transfer(
        ApplyView& view,
        AccountID const& from,
        AccountID const& to,
        AmountType const& amount,
        beast::Journal j,
        TransferOptions const& options = {}) const
    {
        return accountSend(
            view,
            from,
            to,
            toSTAmount(amount, asset()),
            j,
            options.sponsorSle,
            options.waiveFee,
            options.allowOverflow);
    }

private:
    ReadView const& view_;
    Issue issue_;
};

/**

 * A multi-purpose token: an MPToken between a holder and an issuance.

 */
class MPTToken
{
public:
    using AmountType = MPTAmount;

    MPTToken(ReadView const& view, MPTIssue const& mptIssue) : view_(view), mptIssue_(mptIssue)
    {
    }

    [[nodiscard]] Asset
    asset() const
    {
        return mptIssue_;
    }

    [[nodiscard]] bool
    isGlobalFrozen() const
    {
        return xrpl::isGlobalFrozen(view_, mptIssue_);
    }

    /**

     * Includes the individual lock and, for a vault share, the underlying asset.

     */
    [[nodiscard]] bool
    isFrozen(AccountID const& account) const
    {
        return xrpl::isFrozen(view_, account, mptIssue_);
    }

    [[nodiscard]] bool
    isDeepFrozen(AccountID const& account) const
    {
        return xrpl::isDeepFrozen(view_, account, mptIssue_);
    }

    [[nodiscard]] TER
    requireAuth(AccountID const& account, AuthType authType = AuthType::Legacy) const
    {
        return xrpl::requireAuth(view_, mptIssue_, account, authType);
    }

    [[nodiscard]] TER
    canTransfer(
        AccountID const& from,
        AccountID const& to,
        WaiveMPTCanTransfer waive = WaiveMPTCanTransfer::No) const
    {
        return xrpl::canTransfer(view_, mptIssue_, from, to, waive);
    }

    [[nodiscard]] Rate
    transferRate() const
    {
        return xrpl::transferRate(view_, mptIssue_.getMptID());
    }

    [[nodiscard]] MPTAmount
    holds(
        AccountID const& account,
        FreezeHandling freezeHandling = FreezeHandling::ZeroIfFrozen,
        AuthHandling authHandling = AuthHandling::ZeroIfUnauthorized,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()}) const
    {
        return toAmount<MPTAmount>(
            accountHolds(view_, account, mptIssue_, freezeHandling, authHandling, j));
    }

    [[nodiscard]] bool
    holdingExists(AccountID const& account) const
    {
        return xrpl::holdingExists(view_, account, asset());
    }

    [[nodiscard]] TER
    transfer(
        ApplyView& view,
        AccountID const& from,
        AccountID const& to,
        AmountType const& amount,
        beast::Journal j,
        TransferOptions const& options = {}) const
    {
        return accountSend(
            view,
            from,
            to,
            toSTAmount(amount, asset()),
            j,
            options.sponsorSle,
            options.waiveFee,
            options.allowOverflow);
    }

private:
    ReadView const& view_;
    MPTIssue mptIssue_;
};

/**

 * What every concrete token class must provide.

 */
template <class T>
concept TokenClass = requires(
    T const& t,
    ApplyView& applyView,
    AccountID const& account,
    typename T::AmountType const& amount,
    beast::Journal j,
    TransferOptions const& options) {
    typename T::AmountType;
    { t.asset() } -> std::same_as<Asset>;
    { t.isGlobalFrozen() } -> std::same_as<bool>;
    { t.isFrozen(account) } -> std::same_as<bool>;
    { t.isDeepFrozen(account) } -> std::same_as<bool>;
    { t.requireAuth(account, AuthType::Legacy) } -> std::same_as<TER>;
    { t.canTransfer(account, account, WaiveMPTCanTransfer::No) } -> std::same_as<TER>;
    { t.transferRate() } -> std::same_as<Rate>;
    {
        t.holds(account, FreezeHandling::ZeroIfFrozen, AuthHandling::ZeroIfUnauthorized, j)
    } -> std::same_as<typename T::AmountType>;
    { t.holdingExists(account) } -> std::same_as<bool>;
    { t.transfer(applyView, account, account, amount, j, options) } -> std::same_as<TER>;
};

static_assert(TokenClass<XRPToken>);
static_assert(TokenClass<IOUToken>);
static_assert(TokenClass<MPTToken>);

/**
 * A token whose type is only known at run time. Holds one of the three
 * concrete classes and forwards every call to it. Amounts are STAmount, since
 * the concrete amount type is not known at compile time; code that knows the
 * type should use XRPToken, IOUToken or MPTToken directly.
 */
class Token
{
public:
    using Variant = std::variant<XRPToken, IOUToken, MPTToken>;

private:
    // Declared first: a deduced return type must be defined before its first use.
    template <class F>
    decltype(auto)
    visit(F&& f) const
    {
        return std::visit(std::forward<F>(f), token_);
    }

    Variant token_;

public:
    Token(ReadView const& view, Asset const& asset)
        : token_(
              asset.holds<MPTIssue>()
                  ? Variant{std::in_place_type<MPTToken>, view, asset.get<MPTIssue>()}
                  : (isXRP(asset.get<Issue>())
                         ? Variant{std::in_place_type<XRPToken>, view}
                         : Variant{std::in_place_type<IOUToken>, view, asset.get<Issue>()}))
    {
    }

    /**

     * The concrete token, for code that needs the typed API.

     */
    [[nodiscard]] Variant const&
    variant() const
    {
        return token_;
    }

    [[nodiscard]] Asset
    asset() const
    {
        return visit([](auto const& t) { return t.asset(); });
    }

    [[nodiscard]] bool
    isGlobalFrozen() const
    {
        return visit([](auto const& t) { return t.isGlobalFrozen(); });
    }

    [[nodiscard]] bool
    isFrozen(AccountID const& account) const
    {
        return visit([&](auto const& t) { return t.isFrozen(account); });
    }

    [[nodiscard]] bool
    isDeepFrozen(AccountID const& account) const
    {
        return visit([&](auto const& t) { return t.isDeepFrozen(account); });
    }

    [[nodiscard]] TER
    requireAuth(AccountID const& account, AuthType authType = AuthType::Legacy) const
    {
        return visit([&](auto const& t) { return t.requireAuth(account, authType); });
    }

    [[nodiscard]] TER
    canTransfer(
        AccountID const& from,
        AccountID const& to,
        WaiveMPTCanTransfer waive = WaiveMPTCanTransfer::No) const
    {
        return visit([&](auto const& t) { return t.canTransfer(from, to, waive); });
    }

    [[nodiscard]] Rate
    transferRate() const
    {
        return visit([](auto const& t) { return t.transferRate(); });
    }

    [[nodiscard]] STAmount
    holds(
        AccountID const& account,
        FreezeHandling freezeHandling = FreezeHandling::ZeroIfFrozen,
        AuthHandling authHandling = AuthHandling::ZeroIfUnauthorized,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()}) const
    {
        return visit([&](auto const& t) {
            return toSTAmount(t.holds(account, freezeHandling, authHandling, j), t.asset());
        });
    }

    [[nodiscard]] bool
    holdingExists(AccountID const& account) const
    {
        return visit([&](auto const& t) { return t.holdingExists(account); });
    }

    /**

     * amount must be denominated in this token's asset.

     */
    [[nodiscard]] TER
    transfer(
        ApplyView& view,
        AccountID const& from,
        AccountID const& to,
        STAmount const& amount,
        beast::Journal j,
        TransferOptions const& options = {}) const
    {
        XRPL_ASSERT(amount.asset() == asset(), "xrpl::Token::transfer : matching asset");
        return visit([&](auto const& t) {
            using Amount = typename std::decay_t<decltype(t)>::AmountType;
            return t.transfer(view, from, to, toAmount<Amount>(amount), j, options);
        });
    }
};

}  // namespace xrpl
