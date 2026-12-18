#include <xrpl/tx/invariants/VaultInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/invariants/InvariantCheckPrivilege.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

namespace xrpl {

namespace {

/*
 * True iff the recorded sfVaultKind identifies a closed-ended vault.
 * Centralizes the presence + enum-value check used by the phase-gate
 * invariants below.
 */
[[nodiscard]] bool
isClosedEnded(std::optional<std::uint8_t> const& vaultKind)
{
    return vaultKind && *vaultKind == std::to_underlying(VaultKind::ClosedEnded);
}

// The paper loss a Loan holds in its vault's LossUnrealized. On a FixedPrecision vault, impairing
// a Loan adds loanVaultExposure, its PrincipalOutstanding. Clearing the impairment, a default and a
// payment take the PrincipalOutstanding the Loan had off again.
[[nodiscard]] Number
impairedPrincipal(SLE const& loan)
{
    XRPL_ASSERT(loan.getType() == ltLOAN, "xrpl::impairedPrincipal : Loan object");
    return loan.isFlag(lsfLoanImpaired) ? Number(loan.at(sfPrincipalOutstanding)) : Number{};
}

// The interest a Loan holds in its vault's YieldUnrealized on a FixedPrecision vault: what is still
// owed less the principal and the management fee. LoanSet, LoanPay and a default move
// YieldUnrealized by the change in it, computed the same way.
[[nodiscard]] Number
scheduledInterest(SLE const& loan)
{
    XRPL_ASSERT(loan.getType() == ltLOAN, "xrpl::scheduledInterest : Loan object");
    return loan.at(sfTotalValueOutstanding) - loan.at(sfPrincipalOutstanding) -
        loan.at(sfManagementFeeOutstanding);
}

}  // namespace

ValidVault::Vault
ValidVault::Vault::make(SLE const& from)
{
    XRPL_ASSERT(from.getType() == ltVAULT, "ValidVault::Vault::make : from Vault object");

    ValidVault::Vault self;
    self.key = from.key();
    self.asset = from.at(sfAsset);
    self.pseudoId = from.getAccountID(sfAccount);
    self.owner = from.at(sfOwner);
    self.shareMPTID = from.getFieldH192(sfShareMPTID);
    self.assetsTotal = from.at(sfAssetsTotal);
    self.assetsAvailable = from.at(sfAssetsAvailable);
    self.assetsMaximum = from.at(sfAssetsMaximum);
    self.lossUnrealized = from.at(sfLossUnrealized);
    self.assetsDeployed = from[~sfAssetsDeployed].value_or(Number{0});
    self.yieldUnrealized = from[~sfYieldUnrealized].value_or(Number{0});
    self.version = decodeVaultVersion(from[~sfLEVersion]);
    self.baseScale = vaultBaseScale(self.asset, from[~sfScale].value_or(0));
    self.vaultKind = from[~sfVaultKind];
    self.subscriptionDate = from[~sfSubscriptionDate];
    self.redemptionDate = from[~sfRedemptionDate];
    return self;
}

bool
ValidVault::Vault::sameAmounts(Vault const& other) const
{
    return assetsAvailable == other.assetsAvailable && assetsTotal == other.assetsTotal &&
        assetsDeployed == other.assetsDeployed && lossUnrealized == other.lossUnrealized &&
        yieldUnrealized == other.yieldUnrealized;
}

ValidVault::Shares
ValidVault::Shares::make(SLE const& from)
{
    XRPL_ASSERT(
        from.getType() == ltMPTOKEN_ISSUANCE,
        "ValidVault::Shares::make : from MPTokenIssuance object");

    ValidVault::Shares self;
    self.share = MPTIssue(makeMptID(from.getFieldU32(sfSequence), from.getAccountID(sfIssuer)));
    self.sharesTotal = from.at(sfOutstandingAmount);
    self.sharesMaximum = from[~sfMaximumAmount].value_or(kMaxMpTokenAmount);
    return self;
}

void
ValidVault::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // If `before` is empty, this means an object is being created, in which
    // case `isDelete` must be false. Otherwise `before` and `after` are set and
    // `isDelete` indicates whether an object is being deleted or modified.
    XRPL_ASSERT(
        after != nullptr && (before != nullptr || !isDelete),
        "xrpl::ValidVault::visitEntry : some object is available");

    // Number balanceDelta will capture the difference (delta) between "before"
    // state (zero if created) and "after" state (zero if destroyed), and
    // preserves value scale (exponent) to round values to the same scale during
    // validation. It is used to validate that the change in account
    // balances matches the change in vault balances, stored to deltas_ at the
    // end of this function.
    DeltaInfo balanceDelta{.delta = kNumZero, .scale = std::nullopt};

    std::int8_t sign = 0;
    if (before)
    {
        switch (before->getType())
        {
            case ltVAULT:
                beforeVault_.push_back(Vault::make(*before));
                break;
            case ltLOAN:
                loanPrincipalDelta_ -= before->at(sfPrincipalOutstanding);
                loanImpairedPrincipalDelta_ -= impairedPrincipal(*before);
                loanInterestDelta_ -= scheduledInterest(*before);
                break;
            case ltMPTOKEN_ISSUANCE:
                // At this moment we have no way of telling if this object holds
                // vault shares or something else. Save it for finalize.
                beforeMPTs_.push_back(Shares::make(*before));
                balanceDelta.delta =
                    static_cast<std::int64_t>(before->getFieldU64(sfOutstandingAmount));
                // MPTs are ints, so the scale is always 0.
                balanceDelta.scale = 0;
                sign = 1;
                break;
            case ltMPTOKEN:
                balanceDelta.delta = static_cast<std::int64_t>(before->getFieldU64(sfMPTAmount));
                // MPTs are ints, so the scale is always 0.
                balanceDelta.scale = 0;
                sign = -1;
                break;
            case ltACCOUNT_ROOT:
                balanceDelta.delta = before->getFieldAmount(sfBalance);
                // Account balance is XRP, which is an int, so the scale is
                // always 0.
                balanceDelta.scale = 0;
                sign = -1;
                break;
            case ltRIPPLE_STATE: {
                auto const amount = before->getFieldAmount(sfBalance);
                balanceDelta.delta = amount;
                // Trust Line balances are STAmounts, so we can use the exponent
                // directly to get the scale.
                balanceDelta.scale = amount.exponent();
                sign = -1;
                break;
            }
            default:;
        }
    }

    if (!isDelete && after)
    {
        switch (after->getType())
        {
            case ltVAULT:
                afterVault_.push_back(Vault::make(*after));
                break;
            case ltLOAN:
                loanPrincipalDelta_ += after->at(sfPrincipalOutstanding);
                loanImpairedPrincipalDelta_ += impairedPrincipal(*after);
                loanInterestDelta_ += scheduledInterest(*after);
                break;
            case ltLOAN_BROKER:
                loanBrokerPseudoId_ = after->at(sfAccount);
                break;
            case ltMPTOKEN_ISSUANCE:
                // At this moment we have no way of telling if this object holds
                // vault shares or something else. Save it for finalize.
                afterMPTs_.push_back(Shares::make(*after));
                balanceDelta.delta -=
                    Number(static_cast<std::int64_t>(after->getFieldU64(sfOutstandingAmount)));
                // MPTs are ints, so the scale is always 0.
                balanceDelta.scale = 0;
                sign = 1;
                break;
            case ltMPTOKEN:
                holders_.push_back(after->at(sfAccount));
                balanceDelta.delta -=
                    Number(static_cast<std::int64_t>(after->getFieldU64(sfMPTAmount)));
                // MPTs are ints, so the scale is always 0.
                balanceDelta.scale = 0;
                sign = -1;
                break;
            case ltACCOUNT_ROOT:
                holders_.push_back(after->at(sfAccount));
                balanceDelta.delta -= Number(after->getFieldAmount(sfBalance));
                // Account balance is XRP, which is an int, so the scale is
                // always 0.
                balanceDelta.scale = 0;
                sign = -1;
                break;
            case ltRIPPLE_STATE: {
                holders_.push_back(after->getFieldAmount(sfLowLimit).getIssuer());
                holders_.push_back(after->getFieldAmount(sfHighLimit).getIssuer());
                auto const amount = after->getFieldAmount(sfBalance);
                balanceDelta.delta -= Number(amount);
                // Trust Line balances are STAmounts, so we can use the exponent
                // directly to get the scale.
                if (amount.exponent() > balanceDelta.scale)
                    balanceDelta.scale = amount.exponent();
                sign = -1;
                break;
            }
            default:;
        }
    }

    UInt256 const key = (before ? before->key() : after->key());
    // Append to deltas if sign is non-zero, i.e. an object of an interesting
    // type has been updated. A transaction may update an object even when
    // its balance has not changed, e.g. transaction fee equals the amount
    // transferred to the account. We intentionally do not compare balanceDelta
    // against zero, to avoid missing such updates.
    if (sign != 0)
    {
        XRPL_ASSERT_PARTS(balanceDelta.scale, "xrpl::ValidVault::visitEntry", "scale initialized");
        balanceDelta.delta *= sign;
        deltas_[key] = balanceDelta;
    }
}

std::optional<ValidVault::DeltaInfo>
ValidVault::deltaAssets(AccountID const& id) const
{
    return deltaAssets(id, afterVault_[0].asset);
}

std::optional<ValidVault::DeltaInfo>
ValidVault::deltaAssets(AccountID const& id, Asset const& vaultAsset) const
{
    auto const lookup = [&](UInt256 const& key) -> std::optional<DeltaInfo> {
        auto const it = deltas_.find(key);
        if (it == deltas_.end())
            return std::nullopt;
        return it->second;
    };

    return std::visit(
        [&]<typename TIss>(TIss const& issue) -> std::optional<DeltaInfo> {
            if constexpr (std::is_same_v<TIss, Issue>)
            {
                if (isXRP(issue))
                    return lookup(keylet::account(id).key);
                auto result = lookup(keylet::trustLine(id, issue).key);
                // Trust-line balance is stored from the low-account's perspective;
                // negate if id is the high account so the delta is in id's terms.
                if (result && id > issue.getIssuer())
                    result->delta = -result->delta;
                return result;
            }
            else if constexpr (std::is_same_v<TIss, MPTIssue>)
            {
                return lookup(keylet::mptoken(issue.getMptID(), id).key);
            }
        },
        vaultAsset.value());
}

std::optional<AccountID>
ValidVault::feePayerAccountRoot(ReadView const& view, STTx const& tx)
{
    auto const feePayer = Transactor::getFeePayer(view, tx);
    if (feePayer.type == FeePayerType::SponsorPreFunded)
        return std::nullopt;
    return feePayer.id;
}

std::optional<ValidVault::DeltaInfo>
ValidVault::deltaAssetsForParty(
    ReadView const& view,
    AccountID const& id,
    STTx const& tx,
    XRPAmount fee,
    bool fix340Enabled) const
{
    auto const& vaultAsset = afterVault_[0].asset;
    auto ret = deltaAssets(id);
    if (!ret.has_value() || !vaultAsset.native())
        return ret;

    if (!fix340Enabled)
    {
        // Legacy behaviour: only tx[sfAccount] was ever considered for a fee
        // correction, and only when STTx::getFeePayerID identified it as the
        // fee payer (which is never true for a sponsor, since
        // self-sponsorship is disallowed). After that sender-only correction
        // a zero delta is collapsed to absence; if the correction does not
        // apply, a present-zero is returned as-is.
        if (id != tx[sfAccount] || tx.getFeePayerID() != id)
            return ret;

        ret->delta += fee.drops();
        if (ret->delta == kZero)
            return std::nullopt;

        return ret;
    }

    // Add the fee back only onto the AccountRoot that actually paid it: an
    // ordinary sender, a delegate, or a co-signed fee sponsor -- but never a
    // pre-funded sponsorship, whose fee is drawn from the ltSponsorship
    // object rather than the sponsor's own XRP balance.
    if (auto const payer = feePayerAccountRoot(view, tx); payer && *payer == id)
        ret->delta += fee.drops();

    // Normalize an economically zero delta to absence regardless of who (if
    // anyone) paid the fee, so a touched-but-unchanged AccountRoot (e.g. the
    // sender in a third-party withdrawal, touched only for sequence/ticket
    // processing) is never misread as a second payout recipient.
    if (ret->delta == kZero)
        return std::nullopt;

    return ret;
}

std::optional<ValidVault::DeltaInfo>
ValidVault::deltaShares(AccountID const& id) const
{
    auto const& afterVault = afterVault_[0];
    auto const it = [&] {
        if (id == afterVault.pseudoId)
            return deltas_.find(keylet::mptokenIssuance(afterVault.shareMPTID).key);
        return deltas_.find(keylet::mptoken(afterVault.shareMPTID, id).key);
    }();

    return it != deltas_.end() ? std::optional<DeltaInfo>(it->second) : std::nullopt;
}

bool
ValidVault::isDustExit(ReadView const& view, AccountID const& holder, Shares const& beforeShares)
    const
{
    // A dust exit exists only under fixLendingProtocolV1_2.
    if (!view.rules().enabled(fixLendingProtocolV1_2))
        return false;

    auto const& beforeVault = beforeVault_[0];

    auto const holderDelta = deltaShares(holder);
    if (!holderDelta || holderDelta->delta >= kZero)
        return false;
    Number const burned = -holderDelta->delta;
    Number const sharesTotal{static_cast<std::int64_t>(beforeShares.sharesTotal)};
    // Burning every outstanding share is a final withdrawal, not a dust exit.
    if (burned >= sharesTotal)
        return false;
    // The whole balance: the holder's share MPToken is gone, or empty.
    if (auto const token = view.read(keylet::mptoken(beforeVault.shareMPTID, holder));
        token && token->getFieldU64(sfMPTAmount) != 0)
        return false;

    // Price the shares as assetsTotalForWithdrawal and sharesToAssetsWithdraw do, without the
    // unrealized loss.
    bool const isFixedPrecision = beforeVault.version == VaultVersion::FixedPrecision;
    Number assetsTotal = beforeVault.assetsTotal;
    if (isFixedPrecision)
    {
        NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
        assetsTotal = beforeVault.assetsAvailable + beforeVault.assetsDeployed;
    }
    // Nothing backs the shares: that zero payout is fixCleanup3_4_0's, not a dust exit.
    if (assetsTotal <= kZero)
        return false;

    try
    {
        return mulDivRound(
                   assetsTotal,
                   burned,
                   sharesTotal,
                   beforeVault.asset,
                   Number::RoundingMode::Downward,
                   isFixedPrecision ? std::optional<int>{beforeVault.baseScale} : std::nullopt) ==
            beast::kZero;
    }
    catch (std::overflow_error const&)
    {
        return false;  // LCOV_EXCL_LINE
    }
}

bool
ValidVault::isVaultEmpty(Vault const& vault)
{
    return vault.assetsAvailable == 0 && vault.assetsTotal == 0;
}

bool
ValidVault::finalizeLoanSet(ReadView const& view, beast::Journal const& j) const
{
    if (afterVault_.empty())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::ValidVault::finalizeLoanSet : vault exists");
        return false;
        // LCOV_EXCL_STOP
    }

    auto const& afterVault = afterVault_[0];

    // Loan origination against a closed-ended vault is only permitted while the vault is in the
    // Investment phase - strictly past SubscriptionDate and before RedemptionDate. Open-ended
    // vaults have NoPhase and are unaffected.
    auto const phase = getVaultPhase(
        view, afterVault.vaultKind, afterVault.subscriptionDate, afterVault.redemptionDate);
    if (phase == VaultPhase::NoPhase)
        return true;

    if (phase != VaultPhase::Investment)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: loan origination only allowed in Investment phase";
        return false;
    }

    return true;
}

namespace {

// sfAssetsTotal, sfAssetsAvailable and sfLossUnrealized are STNumber fields
// with kSmdNeedsAsset, so IOU writes go through associateAsset -> roundToAsset
// -> STAmount quantization. Since assetsTotal is the largest number, it lands
// on the coarsest decimal grid, and strict equality on the deltas can fire on
// a single unit of quantization noise even when the underlying flow is
// correct. Absorb one unit at the coarsest scale.
//
// XRP and MPT are integer-domain assets (Asset::integral() is true) with no
// sub-ULP quantization; treating a whole drop / MPT unit as "noise" would
// hide real accounting bugs. Keep the strict comparison there. Note that
// gating on the sign of `scale` would be wrong: IOU amounts >= 1e15 have a
// non-negative STAmount exponent but still quantize.
[[nodiscard]] bool
agreesWithinOneUnit(Number const& lhs, Number const& rhs, Asset const& asset, std::int32_t scale)
{
    if (asset.integral())
        return lhs == rhs;
    auto const diff = lhs - rhs;
    Number const tolerance{1, scale};
    return (diff < beast::kZero ? -diff : diff) <= tolerance;
}

// L, T and A are each independently quantized; the strict L <= T - A check
// can fire on residual noise even when the true relationship holds. Tolerate
// one unit at scale(assetsTotal) - the coarsest of the three grids. As with
// the delta check above, the tolerance is meaningful only for IOU
// (Asset::integral() is false); XRP and MPT keep the strict comparison.
[[nodiscard]] bool
lessOrEqualPlusOneUnit(Number const& lhs, Number const& rhs, Asset const& asset, std::int32_t scale)
{
    if (asset.integral())
        return lhs <= rhs;
    return lhs <= rhs + Number{1, scale};
}

// A transfer is booked on two trust lines independently and each side rounds
// to nearest on its own grid, so the receiving side can legitimately end up
// ahead of the paying side by half a unit of each grid. A stored balance is
// rounded twice on the way there: the sum is first held as a Number, which
// keeps at least 18 digits (19 while the mantissa fits in an int64), and only
// then rounded onto the 16-digit grid, so the first step can move it by half a
// unit two places below the grid. A receiving balance that ends closer to zero
// than the smallest IOU amount is flushed to zero, which can add up to that
// amount on top.
//
// The two deltas and their difference are Number arithmetic too. Vault
// transactions always run with the Large mantissa range, where each of these
// three operations is off by under 5.5e-19 of its result, so together they are
// off by under 1.1e-18 of gain + loss. The bound allows 2e-18 of it. A gain
// beyond all that was not paid for by the other side.
//
// agreesWithinOneUnit cannot see this: it rounds both sides to the coarser
// grid first, so a small payment that rounds to zero there is
// indistinguishable from a whole coarse unit credited on top of it. A payer
// that did not move at all has no grid to round on, so the receiver may then
// gain nothing beyond its own rounding noise. XRP and MPT are exact: the
// receiver may not gain more than the payer lost.
//
// This bound is one-sided and does not replace agreesWithinOneUnit, which
// also catches a receiver that gets too little. Keep both checks.
[[nodiscard]] bool
receiverGainIsPaidFor(
    ValidVault::DeltaInfo const& receiver,
    ValidVault::DeltaInfo const& payer,
    Asset const& asset)
{
    Number const gain = receiver.delta;
    Number const loss = payer.delta * -1;
    if (asset.integral())
        return gain <= loss;
    auto const roundingAllowance = [](std::optional<int> scale) -> Number {
        if (!scale)
            return Number{};
        Number const halfGridUnit{5, *scale - 1};
        Number const doubleRoundingSlack{5, *scale - 3};
        return halfGridUnit + doubleRoundingSlack;
    };
    Number const smallestIou{static_cast<std::int64_t>(STAmount::kMinValue), STAmount::kMinOffset};
    Number const relativeArithmeticError{2, -18};
    Number const tolerance = roundingAllowance(receiver.scale) + roundingAllowance(payer.scale) +
        smallestIou + (gain + loss) * relativeArithmeticError;
    return gain - loss <= tolerance;
}

}  // namespace

bool
ValidVault::finalizeLoanBalances(STTx const& tx, beast::Journal const& j) const
{
    XRPL_ASSERT(
        !afterVault_.empty() && !beforeVault_.empty(),
        "xrpl::ValidVault::finalizeLoanBalances : vault updated");
    auto const& afterVault = afterVault_[0];
    auto const& beforeVault = beforeVault_[0];
    bool result = true;

    // AssetsAvailable and the pseudo-account balance are the same 16-digit sum, so they move by
    // exactly the same amount.
    Number const availableDelta = afterVault.assetsAvailable - beforeVault.assetsAvailable;
    DeltaInfo const noChange{.delta = kZero, .scale = std::nullopt};
    DeltaInfo const vaultDelta = deltaAssets(afterVault.pseudoId).value_or(noChange);
    if (vaultDelta.delta != availableDelta)
    {
        JLOG(j.fatal()) << "Invariant failed: loan transaction must change vault balance and "
                           "assets available by equal amount";
        result = false;
    }

    if (auto const sharesDelta = deltaShares(afterVault.pseudoId);
        sharesDelta && sharesDelta->delta != kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: loan transaction must not change vault shares";
        result = false;
    }

    // LoanSet adds the new Loan's principal, LoanPay takes off the principal paid and a default
    // the Loan's whole principal. None of them rounds AssetsDeployed.
    if (afterVault.assetsDeployed - beforeVault.assetsDeployed != loanPrincipalDelta_)
    {
        JLOG(j.fatal()) << "Invariant failed: loan transaction must change AssetsDeployed by the "
                           "change in its loans' PrincipalOutstanding";
        result = false;
    }

    if (afterVault.lossUnrealized - beforeVault.lossUnrealized != loanImpairedPrincipalDelta_)
    {
        JLOG(j.fatal()) << "Invariant failed: loan transaction must change loss unrealized by "
                           "the change in its impaired loans' PrincipalOutstanding";
        result = false;
    }

    // LoanSet adds the new Loan's interest, LoanPay the change in the Loan's interest and a default
    // takes the Loan's whole interest off. None of them rounds YieldUnrealized.
    if (afterVault.yieldUnrealized - beforeVault.yieldUnrealized != loanInterestDelta_)
    {
        JLOG(j.fatal()) << "Invariant failed: loan transaction must change yield unrealized by "
                           "the change in its loans' interest outstanding";
        result = false;
    }

    switch (tx.getTxnType())
    {
        case ttLOAN_SET:
            if (availableDelta != -Number(tx[sfPrincipalRequested]))
            {
                JLOG(j.fatal()) << "Invariant failed: loan origination must lower assets "
                                   "available by the principal";
                result = false;
            }
            break;
        case ttLOAN_PAY:
            if (availableDelta < kZero)
            {
                JLOG(j.fatal()) << "Invariant failed: loan payment must not lower assets "
                                   "available";
                result = false;
            }
            break;
        case ttLOAN_MANAGE:
            if (tx.isFlag(tfLoanDefault))
            {
                // The cover goes from the LoanBroker pseudo-account to the vault pseudo-account.
                // receiverGainIsPaidFor accepts a vault that loses, so check that separately.
                DeltaInfo const brokerDelta =
                    (loanBrokerPseudoId_ ? deltaAssets(*loanBrokerPseudoId_) : std::nullopt)
                        .value_or(noChange);
                if (availableDelta < kZero ||
                    !receiverGainIsPaidFor(vaultDelta, brokerDelta, afterVault.asset))
                {
                    JLOG(j.fatal()) << "Invariant failed: loan default must not lower assets "
                                       "available or credit the vault more than the loan "
                                       "broker pays";
                    result = false;
                }
                if (afterVault.yieldUnrealized > beforeVault.yieldUnrealized)
                {
                    JLOG(j.fatal()) << "Invariant failed: loan default must not raise yield "
                                       "unrealized";
                    result = false;
                }
            }
            else if (
                availableDelta != kZero ||
                afterVault.yieldUnrealized != beforeVault.yieldUnrealized)
            {
                JLOG(j.fatal()) << "Invariant failed: loan impairment must not change assets "
                                   "available or yield unrealized";
                result = false;
            }
            break;
        default:
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::ValidVault::finalizeLoanBalances : loan transaction");
            return false;
            // LCOV_EXCL_STOP
    }

    return result;
}

bool
ValidVault::finalizeNonVault(ReadView const& view, beast::Journal const& j) const
{
    // The FixedPrecision vault whose pseudo-account is id, if any.
    auto const vaultOf = [&](AccountID const& id) -> SLE::const_pointer {
        auto const sleAccount = view.read(keylet::account(id));
        if (!sleAccount || !sleAccount->isFieldPresent(sfVaultID))
            return nullptr;
        auto sleVault = view.read(keylet::vault(sleAccount->at(sfVaultID)));
        if (!sleVault || getVaultVersion(sleVault) != VaultVersion::FixedPrecision)
            return nullptr;
        return sleVault;
    };

    bool result = true;
    for (auto const& id : holders_)
    {
        auto const sleVault = vaultOf(id);
        if (!sleVault)
            continue;
        if (auto const delta = deltaAssets(id, sleVault->at(sfAsset));
            delta && delta->delta != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: non-vault transaction must not change a vault's "
                               "balance";
            result = false;
        }
    }

    // A share transfer between holders leaves OutstandingAmount as it is.
    for (auto const& after : afterMPTs_)
    {
        auto const sleVault = vaultOf(after.share.getIssuer());
        if (!sleVault || sleVault->at(sfShareMPTID) != after.share.getMptID())
            continue;
        auto const before = std::ranges::find_if(
            beforeMPTs_, [&](Shares const& shares) { return shares.share == after.share; });
        std::uint64_t const sharesBefore = before != beforeMPTs_.end() ? before->sharesTotal : 0;
        if (after.sharesTotal != sharesBefore)
        {
            JLOG(j.fatal()) << "Invariant failed: non-vault transaction must not change a vault's "
                               "shares";
            result = false;
        }
    }

    return result;
}

std::int32_t
ValidVault::computeVaultMinScale(DeltaInfo const& vaultDelta, Rules const& rules) const
{
    // Returns the posterior `assetsTotal` scale.
    //
    // 1. Because STAmounts are normalized, `assetsTotal` (being >= `assetsAvailable`)
    // safely represents the coarsest exponent needed for both fields.
    //
    // 2. The scale may decrease (withdraw/clawback) or increase (deposit). In both cases
    // we ensure the vault is in a legitimate state in the post-transaction scale.
    auto const& afterVault = afterVault_[0];
    auto const& vaultAsset = afterVault.asset;
    if (rules.enabled(fixCleanup3_2_0))
    {
        NumberRoundModeGuard const roundGuard(Number::RoundingMode::ToNearest);
        return scale(afterVault.assetsTotal, vaultAsset);
    }

    auto const& beforeVault = beforeVault_[0];
    auto const totalDelta =
        DeltaInfo::makeDelta(beforeVault.assetsTotal, afterVault.assetsTotal, vaultAsset);
    auto const availableDelta =
        DeltaInfo::makeDelta(beforeVault.assetsAvailable, afterVault.assetsAvailable, vaultAsset);
    return computeCoarsestScale({vaultDelta, totalDelta, availableDelta});
}

bool
ValidVault::checkTotalsAddUp(
    Vault const& afterVault,
    Vault const& beforeVault,
    Asset const& vaultAsset,
    bool fix340Enabled,
    std::int32_t minScale,
    Number const& roundedVaultDelta,
    Number const& exactVaultDelta,
    char const* verb,
    beast::Journal const& j)
{
    bool result = true;

    // FixedPrecision: the stored AssetsTotal is a Downward-floored cache
    // (AA + AD), not an exact running total, so comparing its delta against
    // the real transfer can be off by more than one unit purely from
    // independent floor-rounding of the two snapshots -- not an accounting
    // bug. The stored-cache-equals-derived-total check elsewhere in finalize,
    // plus the AssetsDeployed-only-changed-by-lending-transactors check,
    // already cover AssetsTotal; only compare it here on Legacy/CashBasis,
    // where AssetsTotal is written exactly alongside AA.
    if (afterVault.version != VaultVersion::FixedPrecision)
    {
        auto const assetTotalDelta =
            roundToAsset(vaultAsset, afterVault.assetsTotal - beforeVault.assetsTotal, minScale);
        bool const totalAddsUp = fix340Enabled
            ? agreesWithinOneUnit(assetTotalDelta, roundedVaultDelta, vaultAsset, minScale)
            : assetTotalDelta == roundedVaultDelta;
        if (!totalAddsUp)
        {
            JLOG(j.fatal()) << "Invariant failed: " << verb
                            << " and assets outstanding must add up";
            result = false;
        }
    }

    auto const assetAvailableDelta = roundToAsset(
        vaultAsset, afterVault.assetsAvailable - beforeVault.assetsAvailable, minScale);
    // FixedPrecision: AssetsAvailable is the exact, single writer
    // (adjustVaultBalances)-managed balance, so its delta must match the real
    // transfer exactly, with no rounding tolerance -- compare the exact
    // deltas, not the values rounded to the posterior AssetsTotal scale.
    bool const availableAddsUp = [&] {
        if (afterVault.version == VaultVersion::FixedPrecision)
        {
            return (afterVault.assetsAvailable - beforeVault.assetsAvailable) == exactVaultDelta;
        }
        if (fix340Enabled)
        {
            return agreesWithinOneUnit(
                assetAvailableDelta, roundedVaultDelta, vaultAsset, minScale);
        }
        return assetAvailableDelta == roundedVaultDelta;
    }();
    if (!availableAddsUp)
    {
        JLOG(j.fatal()) << "Invariant failed: " << verb << " and assets available must add up";
        result = false;
    }

    return result;
}

bool
ValidVault::finalize(
    STTx const& tx,
    TER const ret,
    XRPAmount const fee,
    ReadView const& view,
    beast::Journal const& j)
{
    bool const enforce = view.rules().enabled(featureSingleAssetVault);
    bool const fix340Enabled = view.rules().enabled(fixCleanup3_4_0);
    bool const fix350Enabled = view.rules().enabled(fixCleanup3_5_0);
    bool const fixLending12Enabled = view.rules().enabled(fixLendingProtocolV1_2);

    if (!isTesSuccess(ret))
        return true;  // Do not perform checks

    if (afterVault_.empty() && beforeVault_.empty())
    {
        if (hasPrivilege(tx, Privilege::MustModifyVault))
        {
            JLOG(j.fatal()) <<  //
                "Invariant failed: vault operation succeeded without modifying "
                "a vault";
            XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : vault noop invariant");
            return !enforce;
        }

        // Pre-fixLendingProtocolV1_2: not a vault operation, not checked.
        // Post-fixLendingProtocolV1_2: must not move a FixedPrecision vault's value.
        return !fixLending12Enabled || finalizeNonVault(view, j);
    }
    if (!(hasPrivilege(tx, Privilege::MustModifyVault) ||
          hasPrivilege(tx, Privilege::MayModifyVault)))
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault updated by a wrong transaction type";
        XRPL_ASSERT(
            enforce,
            "xrpl::ValidVault::finalize : illegal vault transaction "
            "invariant");
        return !enforce;  // Also not a vault operation
    }

    if (beforeVault_.size() > 1 || afterVault_.size() > 1)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault operation updated more than single vault";
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : single vault invariant");
        return !enforce;  // That's all we can do here
    }

    auto const txnType = tx.getTxnType();

    // We do special handling for ttVAULT_DELETE first, because it's the only
    // vault-modifying transaction without an "after" state of the vault
    if (afterVault_.empty())
    {
        if (txnType != ttVAULT_DELETE)
        {
            JLOG(j.fatal()) <<  //
                "Invariant failed: vault deleted by a wrong transaction type";
            XRPL_ASSERT(
                enforce,
                "xrpl::ValidVault::finalize : illegal vault deletion "
                "invariant");
            return !enforce;  // That's all we can do here
        }

        // Note, if afterVault_ is empty then we know that beforeVault_ is not
        // empty, as enforced at the top of this function
        auto const& beforeVault = beforeVault_[0];

        // At this moment we only know a vault is being deleted and there
        // might be some MPTokenIssuance objects which are deleted in the
        // same transaction. Find the one matching this vault.
        auto const deletedShares = [&] -> std::optional<Shares> {
            for (auto const& e : beforeMPTs_)
            {
                if (e.share.getMptID() == beforeVault.shareMPTID)
                    return e;
            }
            return std::nullopt;
        }();

        if (!deletedShares)
        {
            JLOG(j.fatal()) << "Invariant failed: deleted vault must also "
                               "delete shares";
            XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : shares deletion invariant");
            return !enforce;  // That's all we can do here
        }

        bool result = true;
        if (deletedShares->sharesTotal != 0)
        {
            JLOG(j.fatal()) << "Invariant failed: deleted vault must have no "
                               "shares outstanding";
            result = false;
        }
        if (beforeVault.assetsTotal != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: deleted vault must have no "
                               "assets outstanding";
            result = false;
        }
        if (beforeVault.assetsAvailable != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: deleted vault must have no "
                               "assets available";
            result = false;
        }

        return result;
    }
    if (txnType == ttVAULT_DELETE)
    {
        JLOG(j.fatal()) << "Invariant failed: vault deletion succeeded without "
                           "deleting a vault";
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : vault deletion invariant");
        return !enforce;  // That's all we can do here
    }

    // Note, `afterVault_.empty()` is handled above
    auto const& afterVault = afterVault_[0];
    XRPL_ASSERT(
        beforeVault_.empty() || beforeVault_[0].key == afterVault.key,
        "xrpl::ValidVault::finalize : single vault operation");

    auto const updatedShares = [&] -> std::optional<Shares> {
        // At this moment we only know that a vault is being updated and there
        // might be some MPTokenIssuance objects which are also updated in the
        // same transaction. Find the one matching the shares to this vault.
        // Note, we expect updatedMPTs collection to be extremely small. For
        // such collections linear search is faster than lookup.
        for (auto const& e : afterMPTs_)
        {
            if (e.share.getMptID() == afterVault.shareMPTID)
                return e;
        }

        auto const sleShares = view.read(keylet::mptokenIssuance(afterVault.shareMPTID));

        return sleShares ? std::optional<Shares>(Shares::make(*sleShares)) : std::nullopt;
    }();

    bool result = true;

    // Universal transaction checks
    // From LendingProtocolV1_1 onwards, vault immutability check is moved to InvariantCheck.cpp
    if (!beforeVault_.empty() && !view.rules().enabled(featureLendingProtocolV1_1))
    {
        auto const& beforeVault = beforeVault_[0];
        if (afterVault.asset != beforeVault.asset || afterVault.pseudoId != beforeVault.pseudoId ||
            afterVault.shareMPTID != beforeVault.shareMPTID)
        {
            JLOG(j.fatal()) << "Invariant failed: violation of vault immutable data";
            result = false;
        }
    }

    if (!updatedShares)
    {
        JLOG(j.fatal()) << "Invariant failed: updated vault must have shares";
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : vault has shares invariant");
        return !enforce;  // That's all we can do here
    }

    if (updatedShares->sharesTotal == 0)
    {
        if (afterVault.assetsTotal != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: updated zero sized "
                               "vault must have no assets outstanding";
            result = false;
        }
        if (afterVault.assetsAvailable != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: updated zero sized "
                               "vault must have no assets available";
            result = false;
        }
        if (afterVault.version == VaultVersion::FixedPrecision &&
            afterVault.assetsDeployed != kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: updated zero sized "
                               "vault must have no AssetsDeployed";
            result = false;
        }
    }
    else if (updatedShares->sharesTotal > updatedShares->sharesMaximum)
    {
        JLOG(j.fatal())  //
            << "Invariant failed: updated shares must not exceed maximum "
            << updatedShares->sharesMaximum;
        result = false;
    }

    if (afterVault.assetsAvailable < kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: assets available must not be negative";
        result = false;
    }

    if (afterVault.assetsAvailable > afterVault.assetsTotal)
    {
        JLOG(j.fatal()) << "Invariant failed: assets available must "
                           "not be greater than assets outstanding";
        result = false;
    }
    else
    {
        bool const gapExceeded = [&] {
            if (afterVault.version == VaultVersion::FixedPrecision)
            {
                // FixedPrecision: both LossUnrealized and AssetsDeployed are exact
                // (never rounded), so compare them directly. AssetsTotal is
                // just a rounded cache of AssetsAvailable + AssetsDeployed and
                // is not the reference this check needs.
                return afterVault.lossUnrealized > afterVault.assetsDeployed;
            }
            if (!fix340Enabled)
            {
                return afterVault.lossUnrealized >
                    afterVault.assetsTotal - afterVault.assetsAvailable;
            }

            auto const s = scale(afterVault.assetsTotal, afterVault.asset);
            return !lessOrEqualPlusOneUnit(
                afterVault.lossUnrealized,
                afterVault.assetsTotal - afterVault.assetsAvailable,
                afterVault.asset,
                s);
        }();
        if (gapExceeded)
        {
            JLOG(j.fatal())  //
                << "Invariant failed: loss unrealized must not exceed "
                   "the difference between assets outstanding and available";
            result = false;
        }
    }

    if (afterVault.version == VaultVersion::FixedPrecision)
    {
        if (afterVault.assetsDeployed < kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: AssetsDeployed must not be negative";
            result = false;
        }
        else if (
            Number(STAmount{afterVault.asset, afterVault.assetsDeployed}) !=
            afterVault.assetsDeployed)
        {
            JLOG(j.fatal())  //
                << "Invariant failed: AssetsDeployed must be exactly representable "
                   "at the vault asset's precision";
            result = false;
        }

        Number const expectedAssetsTotal = [&] {
            NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
            return Number(
                STAmount{afterVault.asset, afterVault.assetsAvailable + afterVault.assetsDeployed});
        }();
        if (afterVault.assetsTotal != expectedAssetsTotal)
        {
            JLOG(j.fatal())  //
                << "Invariant failed: stored AssetsTotal must equal AssetsAvailable "
                   "plus AssetsDeployed, rounded Downward";
            result = false;
        }

        if (afterVault.yieldUnrealized < kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: YieldUnrealized must not be negative";
            result = false;
        }
    }

    if (fix340Enabled && afterVault.lossUnrealized < kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: loss unrealized must not be negative";
        result = false;
    }

    if (afterVault.assetsTotal < kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: assets outstanding must not be negative";
        result = false;
    }

    if (afterVault.assetsMaximum < kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: assets maximum must not be negative";
        result = false;
    }

    // Thanks to this check we can simply do `assert(!beforeVault_.empty()` when
    // enforcing invariants on transaction types other than ttVAULT_CREATE
    if (beforeVault_.empty() && txnType != ttVAULT_CREATE)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault created by a wrong transaction type";
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : vault creation invariant");
        return !enforce;  // That's all we can do here
    }

    // ttLOAN_SET, ttLOAN_PAY and ttLOAN_MANAGE are the only transactors allowed to
    // write AssetsDeployed and YieldUnrealized; any new transactor that writes
    // either field must be added to both allow-lists below.
    if (afterVault.version == VaultVersion::FixedPrecision && !beforeVault_.empty() &&
        afterVault.assetsDeployed != beforeVault_[0].assetsDeployed && txnType != ttLOAN_SET &&
        txnType != ttLOAN_PAY && txnType != ttLOAN_MANAGE)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault transaction must not change AssetsDeployed";
        result = false;
    }

    if (!beforeVault_.empty() && afterVault.lossUnrealized != beforeVault_[0].lossUnrealized &&
        txnType != ttLOAN_MANAGE && txnType != ttLOAN_PAY)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault transaction must not change loss "
            "unrealized";
        result = false;
    }

    if (afterVault.version == VaultVersion::FixedPrecision && !beforeVault_.empty() &&
        afterVault.yieldUnrealized != beforeVault_[0].yieldUnrealized && txnType != ttLOAN_SET &&
        txnType != ttLOAN_PAY && txnType != ttLOAN_MANAGE)
    {
        JLOG(j.fatal()) <<  //
            "Invariant failed: vault transaction must not change yield "
            "unrealized";
        result = false;
    }

    // Immutability of VaultKind, SubscriptionDate and RedemptionDate is enforced by
    // NoModifiedUnmodifiableFields in InvariantCheck.cpp.

    auto const beforeShares = [&] -> std::optional<Shares> {
        if (beforeVault_.empty())
            return std::nullopt;
        auto const& beforeVault = beforeVault_[0];

        for (auto const& e : beforeMPTs_)
        {
            if (e.share.getMptID() == beforeVault.shareMPTID)
                return e;
        }
        return std::nullopt;
    }();

    if (!beforeShares &&
        (tx.getTxnType() == ttVAULT_DEPOSIT ||   //
         tx.getTxnType() == ttVAULT_WITHDRAW ||  //
         tx.getTxnType() == ttVAULT_CLAWBACK))
    {
        JLOG(j.fatal()) << "Invariant failed: vault operation succeeded "
                           "without updating shares";
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : shares noop invariant");
        return !enforce;  // That's all we can do here
    }

    auto const& vaultAsset = afterVault.asset;

    // Technically this does not need to be a lambda, but it's more
    // convenient thanks to early "return false"; the not-so-nice
    // alternatives are several layers of nested if/else or more complex
    // (i.e. brittle) if statements.
    result &= [&] {
        switch (txnType)
        {
            case ttVAULT_CREATE: {
                bool result = true;

                if (!beforeVault_.empty())
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: create operation must not have "
                           "updated a vault";
                    result = false;
                }

                if (afterVault.assetsAvailable != kZero || afterVault.assetsTotal != kZero ||
                    afterVault.lossUnrealized != kZero || updatedShares->sharesTotal != 0 ||
                    (afterVault.version == VaultVersion::FixedPrecision &&
                     (afterVault.assetsDeployed != kZero || afterVault.yieldUnrealized != kZero)))
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: created vault must be empty";
                    result = false;
                }

                if (afterVault.pseudoId != updatedShares->share.getIssuer())
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: shares issuer and vault "
                           "pseudo-account must be the same";
                    result = false;
                }

                auto const sleSharesIssuer =
                    view.read(keylet::account(updatedShares->share.getIssuer()));
                if (!sleSharesIssuer)
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: shares issuer must exist";
                    return false;
                }

                if (!isPseudoAccount(sleSharesIssuer))
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: shares issuer must be a "
                           "pseudo-account";
                    result = false;
                }

                if (auto const vaultId = (*sleSharesIssuer)[~sfVaultID];
                    !vaultId || *vaultId != afterVault.key)
                {
                    JLOG(j.fatal())  //
                        << "Invariant failed: shares issuer pseudo-account "
                           "must point back to the vault";
                    result = false;
                }

                if (isClosedEnded(afterVault.vaultKind))
                {
                    if (!afterVault.subscriptionDate || !afterVault.redemptionDate)
                    {
                        JLOG(j.fatal())  //
                            << "Invariant failed: closed-ended vault must have SubscriptionDate "
                               "and RedemptionDate";
                        result = false;
                    }
                    else if (!isValidClosedEndedGap(
                                 view.rules(),
                                 *afterVault.subscriptionDate,
                                 *afterVault.redemptionDate))
                    {
                        JLOG(j.fatal())  //
                            << "Invariant failed: closed-ended vault RedemptionDate - "
                               "SubscriptionDate must be within [MIN_INVESTMENT_PERIOD, "
                               "MAX_INVESTMENT_PERIOD)";
                        result = false;
                    }
                }

                return result;
            }
            case ttVAULT_SET: {
                bool result = true;

                XRPL_ASSERT(
                    !beforeVault_.empty(), "xrpl::ValidVault::finalize : set updated a vault");
                auto const& beforeVault = beforeVault_[0];

                auto const vaultDeltaAssets = deltaAssets(afterVault.pseudoId);
                if (vaultDeltaAssets)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: set must not change vault balance";
                    result = false;
                }

                if (beforeVault.assetsTotal != afterVault.assetsTotal)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: set must not change assets "
                        "outstanding";
                    result = false;
                }

                // AssetsTotal may exceed AssetsMaximum when the excess is interest. After
                // fixCleanup3_4_0, only reject a VaultSet that supplies sfAssetsMaximum or
                // otherwise changes the cap to a nonzero value still below AssetsTotal.
                if (afterVault.assetsMaximum > kZero &&
                    afterVault.assetsTotal > afterVault.assetsMaximum &&
                    (!fix340Enabled || tx.isFieldPresent(sfAssetsMaximum) ||
                     beforeVault.assetsMaximum != afterVault.assetsMaximum))
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: set assets outstanding must not "
                        "exceed assets maximum";
                    result = false;
                }

                if (beforeVault.assetsAvailable != afterVault.assetsAvailable)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: set must not change assets "
                        "available";
                    result = false;
                }

                if (beforeShares && updatedShares &&
                    beforeShares->sharesTotal != updatedShares->sharesTotal)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: set must not change shares "
                        "outstanding";
                    result = false;
                }

                return result;
            }
            case ttVAULT_DEPOSIT: {
                bool result = true;

                XRPL_ASSERT(
                    !beforeVault_.empty(), "xrpl::ValidVault::finalize : deposit updated a vault");
                auto const& beforeVault = beforeVault_[0];

                // Deposit is only allowed while the vault is in NoPhase or
                // Subscription.
                auto const depositPhase = getVaultPhase(
                    view,
                    afterVault.vaultKind,
                    afterVault.subscriptionDate,
                    afterVault.redemptionDate);
                if (depositPhase != VaultPhase::NoPhase && depositPhase != VaultPhase::Subscription)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: deposit only allowed in "
                        "Subscription or NoPhase";
                    result = false;
                }

                auto const maybeVaultDeltaAssets = deltaAssets(afterVault.pseudoId);
                if (!maybeVaultDeltaAssets)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: deposit must change vault balance";
                    return false;  // That's all we can do
                }

                // Get the posterior scale to round calculations to
                auto const minScale = computeVaultMinScale(*maybeVaultDeltaAssets, view.rules());

                auto const vaultDeltaAssets =
                    roundToAsset(vaultAsset, maybeVaultDeltaAssets->delta, minScale);
                auto const txAmount = roundToAsset(vaultAsset, tx[sfAmount], minScale);

                if (vaultDeltaAssets > txAmount)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: deposit must not change vault "
                        "balance by more than deposited amount";
                    result = false;
                }

                // FixedPrecision: AssetsAvailable is exact and the pseudo-account
                // delta is exact; rounding either one down to the posterior
                // AssetsTotal scale before the sign check can turn a legitimate
                // sub-unit deposit into a false zero. Compare the exact deltas
                // instead; Legacy/CashBasis keep the rounded comparison.
                bool const isFixedPrecision = afterVault.version == VaultVersion::FixedPrecision;
                Number const exactVaultDeltaAssets = maybeVaultDeltaAssets->delta;
                Number const signCheckDeltaAssets =
                    isFixedPrecision ? exactVaultDeltaAssets : vaultDeltaAssets;

                if (signCheckDeltaAssets <= kZero)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: deposit must increase vault balance";
                    result = false;
                }

                // Any payments (including deposits) made by the issuer
                // do not change their balance, but create funds instead.
                bool const issuerDeposit = [&] -> bool {
                    if (vaultAsset.native())
                        return false;
                    return tx[sfAccount] == vaultAsset.getIssuer();
                }();

                if (!issuerDeposit)
                {
                    auto const maybeAccDeltaAssets =
                        deltaAssetsForParty(view, tx[sfAccount], tx, fee, fix340Enabled);
                    if (!maybeAccDeltaAssets)
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: deposit must change depositor balance";
                        return false;
                    }
                    // Same rounding rule as VaultDeposit's roundsToZeroForDepositor under
                    // fixLendingProtocolV1_2; change both together.
                    auto const depositorScale = computeCoarsestScale({*maybeAccDeltaAssets});
                    auto const localMinScale = std::max(minScale, depositorScale);

                    auto const accountDeltaAssets =
                        roundToAsset(vaultAsset, maybeAccDeltaAssets->delta, localMinScale);
                    auto const localVaultDeltaAssets =
                        roundToAsset(vaultAsset, vaultDeltaAssets, localMinScale);

                    // For IOUs, if the deposit amount is not-representable at depositor trustline
                    // scale deposit amount could round to zero, giving depositor shares for no
                    // assets. Unlike withdrawal, we do not allow that.
                    if (accountDeltaAssets >= kZero)
                    {
                        JLOG(j.fatal())
                            << "Invariant failed: deposit must decrease depositor balance";
                        result = false;
                    }

                    bool const acctVaultAddsUp = fix340Enabled
                        ? agreesWithinOneUnit(
                              localVaultDeltaAssets * -1,
                              accountDeltaAssets,
                              vaultAsset,
                              localMinScale)
                        : localVaultDeltaAssets * -1 == accountDeltaAssets;
                    if (!acctVaultAddsUp)
                    {
                        JLOG(j.fatal()) << "Invariant failed: " <<  //
                            "deposit must change vault and depositor balance by equal amount";
                        result = false;
                    }

                    // The one-unit tolerance above is symmetric and taken on the coarser of
                    // the two grids, so it accepts a vault gaining a whole unit of a coarse
                    // depositor grid on top of what the depositor paid. Bound the exact
                    // vault inflow by the exact depositor outflow instead.
                    // Pre-fixLendingProtocolV1_2: not checked.
                    // Post-fixLendingProtocolV1_2: rejected.
                    bool const vaultGainPaidFor = !fixLending12Enabled ||
                        receiverGainIsPaidFor(
                            *maybeVaultDeltaAssets, *maybeAccDeltaAssets, vaultAsset);
                    if (!vaultGainPaidFor)
                    {
                        JLOG(j.fatal()) << "Invariant failed: " <<  //
                            "deposit must not increase vault balance by more than depositor "
                            "balance decreased";
                        result = false;
                    }
                }

                if (afterVault.assetsMaximum > kZero &&
                    afterVault.assetsTotal > afterVault.assetsMaximum)
                {
                    JLOG(j.fatal()) << "Invariant failed: " <<  //
                        "deposit assets outstanding must not exceed assets maximum";
                    result = false;
                }

                auto const maybeAccDeltaShares = deltaShares(tx[sfAccount]);
                if (!maybeAccDeltaShares)
                {
                    JLOG(j.fatal()) << "Invariant failed: deposit must change depositor shares";
                    return false;  // That's all we can do
                }
                // We don't round shares, they are integral MPT
                auto const& accountDeltaShares = *maybeAccDeltaShares;
                if (accountDeltaShares.delta <= kZero)
                {
                    JLOG(j.fatal()) << "Invariant failed: deposit must increase depositor shares";
                    result = false;
                }

                auto const maybeVaultDeltaShares = deltaShares(afterVault.pseudoId);
                if (!maybeVaultDeltaShares || maybeVaultDeltaShares->delta == kZero)
                {
                    JLOG(j.fatal()) << "Invariant failed: deposit must change vault shares";
                    return false;  // That's all we can do
                }

                // We don't round shares, they are integral MPT
                auto const& vaultDeltaShares = *maybeVaultDeltaShares;
                if (vaultDeltaShares.delta * -1 != accountDeltaShares.delta)
                {
                    JLOG(j.fatal()) << "Invariant failed: " <<  //
                        "deposit must change depositor and vault shares by equal amount";
                    result = false;
                }

                if (!checkTotalsAddUp(
                        afterVault,
                        beforeVault,
                        vaultAsset,
                        fix340Enabled,
                        minScale,
                        vaultDeltaAssets,
                        exactVaultDeltaAssets,
                        "deposit",
                        j))
                    result = false;

                return result;
            }
            case ttVAULT_WITHDRAW: {
                bool result = true;

                XRPL_ASSERT(
                    !beforeVault_.empty(),
                    "xrpl::ValidVault::finalize : withdrawal updated a vault");
                auto const& beforeVault = beforeVault_[0];

                // Withdrawal from a closed-ended vault is not allowed during the Investment phase
                // (strictly past SubscriptionDate, before RedemptionDate).
                if (getVaultPhase(
                        view,
                        afterVault.vaultKind,
                        afterVault.subscriptionDate,
                        afterVault.redemptionDate) == VaultPhase::Investment)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: withdrawal not allowed during "
                        "Investment phase";
                    result = false;
                }

                auto const maybeVaultDeltaAssets = deltaAssets(afterVault.pseudoId);

                // Post-fixCleanup3_4_0: a withdrawal that redeems shares from a
                // pool with no effective value left to back them (e.g. fully
                // impaired/insolvent) legitimately moves zero assets on both
                // sides — VaultWithdraw::doApply does not touch either
                // balance-holding entry for a zero-value transfer, so no delta
                // is recorded. VaultWithdraw::doApply separately rejects
                // (tecPRECISION_LOSS) the case where a *positive* per-share
                // value merely rounds down to zero, so a missing delta while
                // the pool still held positive effective value indicates a
                // real accounting bug, not this exception.
                //
                // Post-fixLendingProtocolV1_2: only a vault that holds nothing qualifies. A fully
                // impaired vault still holds its loans, which back the shares if they recover.
                // The stored AssetsTotal is zero exactly when AssetsAvailable + AssetsDeployed is.
                bool const nothingBacksShares = fixLending12Enabled
                    ? beforeVault.assetsTotal == kZero
                    : beforeVault.assetsTotal == beforeVault.lossUnrealized;
                bool const zeroDeltaIsLegitimate = !maybeVaultDeltaAssets &&
                    ((fix340Enabled && nothingBacksShares) ||
                     (beforeShares && isDustExit(view, tx[sfAccount], *beforeShares)));

                if (!maybeVaultDeltaAssets && !zeroDeltaIsLegitimate)
                {
                    JLOG(j.fatal()) << "Invariant failed: withdrawal must change vault balance";
                    return false;  // That's all we can do
                }

                DeltaInfo const vaultDeltaAssets = maybeVaultDeltaAssets.value_or(
                    DeltaInfo{.delta = kNumZero, .scale = std::nullopt});

                // Get the posterior scale to round calculations to
                auto const minScale = computeVaultMinScale(vaultDeltaAssets, view.rules());

                auto const vaultPseudoDeltaAssets =
                    roundToAsset(vaultAsset, vaultDeltaAssets.delta, minScale);

                // FixedPrecision: AssetsAvailable is exact and the pseudo-account
                // delta is exact; rounding either one down to the posterior
                // AssetsTotal scale before the sign check can turn a legitimate
                // sub-unit withdrawal into a false zero and reject it. Compare
                // the exact deltas instead; Legacy/CashBasis keep the rounded
                // comparison.
                bool const isFixedPrecision = afterVault.version == VaultVersion::FixedPrecision;
                Number const signCheckDeltaAssets =
                    isFixedPrecision ? vaultDeltaAssets.delta : vaultPseudoDeltaAssets;

                if (!zeroDeltaIsLegitimate && signCheckDeltaAssets >= kZero)
                {
                    JLOG(j.fatal()) << "Invariant failed: withdrawal must decrease vault balance";
                    result = false;
                }

                // Any payments (including withdrawal) going to the issuer
                // do not change their balance, but destroy funds instead.
                bool const issuerWithdrawal = [&] -> bool {
                    if (vaultAsset.native())
                        return false;
                    auto const destination = tx[~sfDestination].value_or(tx[sfAccount]);
                    return destination == vaultAsset.getIssuer();
                }();

                if (!issuerWithdrawal)
                {
                    // Identify the intended recipient explicitly from
                    // sfDestination (falling back to sfAccount for a
                    // self-withdrawal), rather than inferring it from which
                    // side happens to show a delta. When a distinct
                    // destination is named, the sending account must not
                    // also show a real economic delta -- that would mean two
                    // accounts were paid, which is always a bug, regardless
                    // of what (if anything) the named destination received.
                    auto const destinationField = tx[~sfDestination];
                    AccountID const recipient = destinationField.value_or(tx[sfAccount]);
                    bool const distinctDestination =
                        destinationField.has_value() && *destinationField != tx[sfAccount];

                    // Intentionally ungated: `fix340Enabled &&` here would let the
                    // pre-amendment sponsored case succeed and change consensus.
                    if (distinctDestination &&
                        deltaAssetsForParty(view, tx[sfAccount], tx, fee, fix340Enabled)
                            .has_value())
                    {
                        JLOG(j.fatal()) <<  //
                            "Invariant failed: withdrawal must change one destination balance";
                        return false;
                    }

                    auto const maybeRecipientDelta =
                        deltaAssetsForParty(view, recipient, tx, fee, fix340Enabled);

                    if (!maybeRecipientDelta.has_value())
                    {
                        // A legitimate zero-value withdrawal moves nothing to
                        // the recipient either; there is nothing left to
                        // cross-check.
                        if (!zeroDeltaIsLegitimate)
                        {
                            JLOG(j.fatal()) <<  //
                                "Invariant failed: withdrawal must change one destination balance";
                            return false;
                        }
                    }
                    else
                    {
                        // A one-sided change is cross-checked even for a
                        // legitimate zero vault delta: the destination must
                        // then have moved by (rounded) zero as well.
                        auto const destinationDelta = *maybeRecipientDelta;

                        // the scale of destinationDelta can be coarser than
                        // minScale, so we take that into account when rounding
                        auto const destinationScale = computeCoarsestScale({destinationDelta});
                        auto const localMinScale = std::max(minScale, destinationScale);

                        auto const roundedDestinationDelta =
                            roundToAsset(vaultAsset, destinationDelta.delta, localMinScale);

                        // Post-fixCleanup3_2_0: Tolerate zero-rounded destination deltas for IOUs
                        // only. If the receiver's trust line sits at a coarser scale, the inflow
                        // may safely round down to zero.
                        //
                        // XRP and MPT remain strict for rounding artifacts.
                        bool const tolerateZeroDelta =
                            view.rules().enabled(fixCleanup3_2_0) && !vaultAsset.integral();
                        auto const invalidBalanceChange = tolerateZeroDelta
                            ? roundedDestinationDelta < kZero
                            : roundedDestinationDelta <= kZero;
                        if (invalidBalanceChange)
                        {
                            JLOG(j.fatal()) <<  //
                                "Invariant failed: withdrawal must increase destination balance";
                            result = false;
                        }

                        auto const localPseudoDeltaAssets =
                            roundToAsset(vaultAsset, vaultPseudoDeltaAssets, localMinScale);
                        auto const rate = transferRate(view, vaultAsset);
                        // Only fixCleanup3_5_0 charges the transfer fee. fixLendingProtocolV1_2
                        // refuses a distinct, non-issuer destination in preclaim, so with it no
                        // withdrawal pays the fee and the destination receives the full outflow.
                        bool const feeAdjustedWithdrawal = fix350Enabled && !fixLending12Enabled &&
                            distinctDestination && !vaultAsset.native() &&
                            tx[sfAccount] != vaultAsset.getIssuer() && rate != kParityRate;
                        auto expectedDestinationDelta = localPseudoDeltaAssets * -1;
                        if (feeAdjustedWithdrawal)
                        {
                            // The fee is taken off the rounded outflow.
                            expectedDestinationDelta =
                                subtractTransferFee(
                                    STAmount{vaultAsset, expectedDestinationDelta}, rate)
                                    .value();
                        }
                        // For IOU assets near a precision boundary the destination's STAmount
                        // exponent can shift, making part of the sent value unrepresentable at
                        // the receiver's new scale — that portion is irreversibly absorbed by the
                        // IOU rail.  Tolerate the mismatch only when the destroyed amount (vault
                        // outflow minus destination inflow, in Number space) is itself sub-ULP at
                        // the destination's scale.  Floor rounding is used so that values exactly
                        // at the step boundary are not mistakenly dismissed.  Any representable
                        // discrepancy indicates a real accounting bug and must be caught.
                        auto const destroyedIsSubUlp = !feeAdjustedWithdrawal &&
                            tolerateZeroDelta &&
                            roundToAsset(
                                vaultAsset,
                                vaultDeltaAssets.delta * -1 - destinationDelta.delta,
                                destinationScale,
                                Number::RoundingMode::Downward) == kZero;
                        bool const withdrawAddsUp = fix340Enabled
                            ? agreesWithinOneUnit(
                                  expectedDestinationDelta,
                                  roundedDestinationDelta,
                                  vaultAsset,
                                  localMinScale)
                            : expectedDestinationDelta == roundedDestinationDelta;
                        if (!destroyedIsSubUlp && !withdrawAddsUp)
                        {
                            JLOG(j.fatal()) << "Invariant failed: " <<  //
                                "withdrawal must change vault and destination balance by equal "
                                "amount";
                            result = false;
                        }

                        // The one-unit tolerance above is symmetric and taken on the coarser
                        // of the two grids, so it accepts a destination gaining a whole unit of
                        // its coarse grid while the vault gave up almost nothing. Bound the
                        // exact destination inflow by the exact vault outflow instead. No
                        // withdrawal pays the transfer fee under fixLendingProtocolV1_2, so the
                        // whole outflow is the bound.
                        // Pre-fixLendingProtocolV1_2: not checked.
                        // Post-fixLendingProtocolV1_2: rejected.
                        bool const destinationGainPaidFor = !fixLending12Enabled ||
                            receiverGainIsPaidFor(destinationDelta, vaultDeltaAssets, vaultAsset);
                        if (!destinationGainPaidFor)
                        {
                            JLOG(j.fatal()) << "Invariant failed: " <<  //
                                "withdrawal must not increase destination balance by more than "
                                "vault balance decreased";
                            result = false;
                        }
                    }
                }

                // We don't round shares, they are integral MPT
                auto const accountDeltaShares = deltaShares(tx[sfAccount]);
                if (!accountDeltaShares)
                {
                    JLOG(j.fatal()) << "Invariant failed: withdrawal must change depositor shares";
                    return false;
                }

                if (accountDeltaShares->delta >= kZero)
                {
                    JLOG(j.fatal())
                        << "Invariant failed: withdrawal must decrease depositor shares";
                    result = false;
                }

                // We don't round shares, they are integral MPT
                auto const vaultDeltaShares = deltaShares(afterVault.pseudoId);
                if (!vaultDeltaShares || vaultDeltaShares->delta == kZero)
                {
                    JLOG(j.fatal()) << "Invariant failed: withdrawal must change vault shares";
                    return false;  // That's all we can do
                }

                if (vaultDeltaShares->delta * -1 != accountDeltaShares->delta)
                {
                    JLOG(j.fatal()) << "Invariant failed: " <<  //
                        "withdrawal must change depositor and vault shares by equal amount";
                    result = false;
                }

                if (!checkTotalsAddUp(
                        afterVault,
                        beforeVault,
                        vaultAsset,
                        fix340Enabled,
                        minScale,
                        vaultPseudoDeltaAssets,
                        vaultDeltaAssets.delta,
                        "withdrawal",
                        j))
                    result = false;

                return result;
            }
            case ttVAULT_CLAWBACK: {
                bool result = true;

                XRPL_ASSERT(
                    !beforeVault_.empty(), "xrpl::ValidVault::finalize : clawback updated a vault");
                auto const& beforeVault = beforeVault_[0];

                if (vaultAsset.native() || vaultAsset.getIssuer() != tx[sfAccount])
                {
                    // The owner can use clawback to force-burn shares when the
                    // vault is empty but there are outstanding shares
                    if (!(beforeShares && beforeShares->sharesTotal > 0 &&
                          isVaultEmpty(beforeVault) && beforeVault.owner == tx[sfAccount]))
                    {
                        JLOG(j.fatal()) << "Invariant failed: " <<  //
                            "clawback may only be performed by the asset issuer, or by the vault "
                            "owner of an empty vault";
                        return false;  // That's all we can do
                    }
                }

                auto const maybeVaultDeltaAssets = deltaAssets(afterVault.pseudoId);
                if (maybeVaultDeltaAssets)
                {
                    auto const minScale =
                        computeVaultMinScale(*maybeVaultDeltaAssets, view.rules());
                    auto const vaultDeltaAssets =
                        roundToAsset(vaultAsset, maybeVaultDeltaAssets->delta, minScale);
                    // FixedPrecision: AssetsAvailable is exact and the
                    // pseudo-account delta is exact; rounding either one down
                    // to the posterior AssetsTotal scale before the sign
                    // check can turn a legitimate sub-unit clawback into a
                    // false zero and reject it. Compare the exact deltas
                    // instead; Legacy/CashBasis keep the rounded comparison.
                    bool const isFixedPrecision =
                        afterVault.version == VaultVersion::FixedPrecision;
                    Number const signCheckDeltaAssets =
                        isFixedPrecision ? maybeVaultDeltaAssets->delta : vaultDeltaAssets;
                    if (signCheckDeltaAssets >= kZero)
                    {
                        JLOG(j.fatal()) << "Invariant failed: clawback must decrease vault balance";
                        result = false;
                    }

                    if (!checkTotalsAddUp(
                            afterVault,
                            beforeVault,
                            vaultAsset,
                            fix340Enabled,
                            minScale,
                            vaultDeltaAssets,
                            maybeVaultDeltaAssets->delta,
                            "clawback",
                            j))
                        result = false;
                }
                else if (
                    !isVaultEmpty(beforeVault) &&
                    !(beforeShares && isDustExit(view, tx[sfHolder], *beforeShares)))
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: clawback must change vault balance";
                    return false;  // That's all we can do
                }
                else if (
                    fixLending12Enabled && afterVault.version == VaultVersion::FixedPrecision &&
                    isVaultEmpty(beforeVault) && !afterVault.sameAmounts(beforeVault))
                {
                    // The owner burns the shares of an empty vault. No assets move, so none of the
                    // vault's amounts may change.
                    JLOG(j.fatal()) << "Invariant failed: clawback from an empty vault must not "
                                       "change vault amounts";
                    result = false;
                }

                // We don't need to round shares, they are integral MPT
                auto const maybeAccountDeltaShares = deltaShares(tx[sfHolder]);
                if (!maybeAccountDeltaShares)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: clawback must change holder shares";
                    return false;  // That's all we can do
                }
                if (maybeAccountDeltaShares->delta >= kZero)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: clawback must decrease holder shares";
                    result = false;
                }

                // We don't need to round shares, they are integral MPT
                auto const vaultDeltaShares = deltaShares(afterVault.pseudoId);
                if (!vaultDeltaShares || vaultDeltaShares->delta == kZero)
                {
                    JLOG(j.fatal()) <<  //
                        "Invariant failed: clawback must change vault shares";
                    return false;  // That's all we can do
                }

                if (vaultDeltaShares->delta * -1 != maybeAccountDeltaShares->delta)
                {
                    JLOG(j.fatal()) << "Invariant failed: " <<  //
                        "clawback must change holder and vault shares by equal amount";
                    result = false;
                }

                return result;
            }

            case ttLOAN_SET:
            case ttLOAN_MANAGE:
            case ttLOAN_PAY: {
                bool result = txnType != ttLOAN_SET || finalizeLoanSet(view, j);
                // Pre-fixLendingProtocolV1_2: not checked.
                // Post-fixLendingProtocolV1_2: checked on FixedPrecision vaults.
                if (fixLending12Enabled && afterVault.version == VaultVersion::FixedPrecision &&
                    !finalizeLoanBalances(tx, j))
                    result = false;
                return result;
            }

            default:
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::ValidVault::finalize : unknown transaction type");
                return false;
                // LCOV_EXCL_STOP
        }
    }();

    if (!result)
    {
        // The comment at the top of this file starting with "assert(enforce)"
        // explains this assert.
        XRPL_ASSERT(enforce, "xrpl::ValidVault::finalize : vault invariants");
        return !enforce;
    }

    return true;
}

[[nodiscard]] ValidVault::DeltaInfo
ValidVault::DeltaInfo::makeDelta(Number const& before, Number const& after, Asset const& asset)
{
    return {
        .delta = after - before,
        .scale = std::max(xrpl::scale(after, asset), xrpl::scale(before, asset)),
    };
}

[[nodiscard]] std::int32_t
ValidVault::computeCoarsestScale(std::vector<DeltaInfo> const& numbers)
{
    if (numbers.empty())
        return 0;

    auto const max = std::ranges::max_element(
        numbers, [](auto const& a, auto const& b) -> bool { return a.scale < b.scale; });
    XRPL_ASSERT_PARTS(
        max->scale, "xrpl::ValidVault::computeCoarsestScale", "scale set for destinationDelta");
    return max->scale.value_or(STAmount::kMaxOffset);
}

}  // namespace xrpl
