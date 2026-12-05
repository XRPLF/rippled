#include <xrpl/tx/transactors/lending/LoanSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

namespace xrpl {

// StartDate is strictly after SubscriptionDate. A min-gap vault must still
// fit a minimum-interval loan plus kLoanRedemptionBuffer. The interval and
// buffer constants are independent; only their sum (plus the +1 for a
// strictly-later StartDate) is required to fit in kMinInvestmentPeriod.
static_assert(kMinInvestmentPeriod >= LoanSet::kMinPaymentInterval + kLoanRedemptionBuffer + 1);

namespace {

/* Checks sfCollateralAmount against the LoanBroker's terms and the Borrower's
 * ability to post it. A broker with sfCollateralAsset requires the field
 * (tecINSUFFICIENT_COLLATERAL) and one without refuses it (tecNO_PERMISSION);
 * the amount must be in sfCollateralAsset, and the
 * Borrower must be able to send that much of it, unfrozen and authorized, to
 * the broker pseudo-account, whose line must be able to take some of it.
 */
TER
checkCollateral(
    ReadView const& view,
    STTx const& tx,
    SLE::ConstRef broker,
    AccountID const& borrower,
    beast::Journal j)
{
    auto const collateralAsset = broker->at(~sfCollateralAsset);
    auto const collateral = tx[~sfCollateralAmount];
    if (!collateralAsset)
    {
        if (!collateral)
            return tesSUCCESS;
        JLOG(j.warn()) << "LoanBroker takes no collateral.";
        return tecNO_PERMISSION;
    }
    if (!collateral)
    {
        JLOG(j.warn()) << "LoanBroker requires CollateralAmount.";
        return tecINSUFFICIENT_COLLATERAL;
    }
    if (collateral->asset() != *collateralAsset)
    {
        JLOG(j.warn()) << "CollateralAmount is not in the LoanBroker's CollateralAsset.";
        return tecWRONG_ASSET;
    }

    if (auto const ter = canPostCollateral(view, borrower, broker->at(sfAccount), *collateral, j))
        return ter;
    if (loanLineMoveAmount(view, broker->at(sfAccount), *collateral, true) <= beast::kZero)
    {
        JLOG(j.warn()) << "CollateralAmount is below the last digit of the pseudo-account's line.";
        return tecPRECISION_LOSS;
    }
    return tesSUCCESS;
}

}  // namespace

bool
LoanSet::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!ctx.rules.enabled(featureLoanCollateral) && ctx.tx.isFieldPresent(sfCollateralAmount))
        return false;
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

std::uint32_t
LoanSet::getFlagsMask(PreflightContext const& ctx)
{
    // tfLoanLease exists only with AccountLeasing.
    if (!ctx.rules.enabled(featureAccountLeasing))
        return tfLoanSetMask | tfLoanLease;
    return tfLoanSetMask;
}

NotTEC
LoanSet::preflight(PreflightContext const& ctx)
{
    using namespace lending;

    auto const& tx = ctx.tx;

    // preflight1 refuses spfSponsorReserve on every transaction type outside
    // isReserveSponsorAllowed, which does not list LoanSet.
    // LCOV_EXCL_START
    if (tx.isFieldPresent(sfSponsorFlags) && isReserveSponsored(tx))
    {
        JLOG(ctx.j.debug()) << "LoanSet: reserve sponsorship is not allowed.";
        return temINVALID_FLAG;
    }
    // LCOV_EXCL_STOP

    // Special case for Batch inner transactions. preflight1 refuses tfInnerBatchTxn while
    // featureBatchV1_1 is disabled.
    if (tx.isFlag(tfInnerBatchTxn) && ctx.rules.enabled(featureBatchV1_1) &&  // LCOV_EXCL_LINE
        !tx.isFieldPresent(sfCounterparty))
    {
        auto const parentBatchId = ctx.parentBatchId.value_or(UInt256{0});
        JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                            << "no Counterparty for inner LoanSet transaction.";
        return temBAD_SIGNER;
    }

    // These extra hoops are because STObjects cannot be Proxy'd from STObject.
    auto const counterPartySig = [&tx] -> std::optional<STObject const> {
        if (tx.isFieldPresent(sfCounterpartySignature))
            return tx.getFieldObject(sfCounterpartySignature);
        return std::nullopt;
    }();
    // A proposed LoanSet is stored unsigned; its CounterpartySignature is
    // collected on-ledger afterward, so its absence here is expected, not an
    // error (On-Chain Cosigner spec §5.3.1.2).
    if (!tx.isFlag(tfInnerBatchTxn) && !counterPartySig && (ctx.flags & TapProposal) == 0)
    {
        JLOG(ctx.j.warn()) << "LoanSet transaction must have a CounterpartySignature.";
        return temBAD_SIGNER;
    }

    if (counterPartySig)
    {
        if (auto const ret =
                xrpl::detail::preflightCheckSigningKey(*counterPartySig, ctx.rules, ctx.j))
            return ret;
    }

    if (auto const data = tx[~sfData];
        data && !data->empty() && !validDataLength(tx[~sfData], kMaxDataPayloadLength))
        return temINVALID;
    for (auto const& field : {&sfLoanServiceFee, &sfLatePaymentFee, &sfClosePaymentFee})
    {
        if (!validNumericMinimum(tx[~*field]))
            return temINVALID;
    }
    // Principal Requested is required
    auto const p = tx[sfPrincipalRequested];
    if (p <= 0)
        return temINVALID;
    if (!validNumericRange(tx[~sfLoanOriginationFee], p))
        return temINVALID;
    if (!validNumericRange(tx[~sfInterestRate], kMaxInterestRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfOverpaymentFee], kMaxOverpaymentFee))
        return temINVALID;
    if (!validNumericRange(tx[~sfLateInterestRate], kMaxLateInterestRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfCloseInterestRate], kMaxCloseInterestRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfOverpaymentInterestRate], kMaxOverpaymentInterestRate))
        return temINVALID;

    if (auto const paymentTotal = tx[~sfPaymentTotal]; paymentTotal && *paymentTotal <= 0)
        return temINVALID;

    auto const paymentInterval = tx[~sfPaymentInterval];
    if (!validNumericMinimum(paymentInterval, LoanSet::kMinPaymentInterval))
        return temINVALID;  // Grace period is between min default value and payment interval
    if (auto const gracePeriod = tx[~sfGracePeriod]; !validNumericRange(
            gracePeriod,
            paymentInterval.value_or(LoanSet::kDefaultPaymentInterval),
            kDefaultGracePeriod))
    {
        return temINVALID;
    }

    // Copied from preflight2
    if (counterPartySig)
    {
        if (auto const ret =
                xrpl::detail::preflightCheckSimulateKeys(ctx.flags, *counterPartySig, ctx.j))
            return *ret;
    }

    if (ctx.tx[sfLoanBrokerID] == beast::kZero)
        return temINVALID;

    if (auto const collateral = tx[~sfCollateralAmount]; collateral && *collateral <= beast::kZero)
        return temBAD_AMOUNT;

    return tesSUCCESS;
}

NotTEC
LoanSet::checkSign(PreclaimContext const& ctx)
{
    if (auto ret = Transactor::checkSign(ctx))
        return ret;

    // Counter signer is optional. If it's not specified, it's assumed to be
    // `LoanBroker.Owner`. Note that we have not checked whether the
    // loanbroker exists at this point.
    auto const counterSigner = [&] -> std::optional<AccountID> {
        if (auto const c = ctx.tx.at(~sfCounterparty))
            return c;

        if (auto const broker = ctx.view.read(keylet::loanBroker(ctx.tx[sfLoanBrokerID])))
            return broker->at(sfOwner);
        return std::nullopt;
    }();
    if (!counterSigner)
        return temBAD_SIGNER;

    // Counterparty signature is optional. Presence is checked in preflight.
    if (!ctx.tx.isFieldPresent(sfCounterpartySignature))
        return tesSUCCESS;
    auto const counterSig = ctx.tx.getFieldObject(sfCounterpartySignature);
    return Transactor::checkSign(
        ctx.view, ctx.flags, ctx.parentBatchId, *counterSigner, counterSig, ctx.j);
}

XRPAmount
LoanSet::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    auto const normalCost = Transactor::calculateBaseFee(view, tx);

    // Compute the additional cost of each signature in the
    // CounterpartySignature, whether a single signature or a multisignature
    XRPAmount const baseFee = view.fees().base;

    // Counterparty signature is optional, but getFieldObject will return an
    // empty object if it's not present.
    auto const counterSig = tx.getFieldObject(sfCounterpartySignature);
    // Each signer adds one more baseFee to the minimum required fee
    // for the transaction. Note that unlike the base class, the single signer
    // is counted if present. It will only be absent in a batch inner
    // transaction.
    std::size_t const signerCount = [&counterSig] -> int {
        // Compute defensively.
        // Assure that "tx" cannot be accessed and cause confusion or miscalculations.
        if (counterSig.isFieldPresent(sfSigners))
            return counterSig.getFieldArray(sfSigners).size();
        return counterSig.isFieldPresent(sfTxnSignature) ? 1 : 0;
    }();

    return normalCost + (signerCount * baseFee);
}

std::vector<OptionaledField<STNumber>> const&
LoanSet::getValueFields()
{
    static std::vector<OptionaledField<STNumber>> const kValueFields{
        ~sfPrincipalRequested,
        ~sfLoanOriginationFee,
        ~sfLoanServiceFee,
        ~sfLatePaymentFee,
        ~sfClosePaymentFee,
        // Overpayment fee is really a rate. Don't check it here.
    };

    return kValueFields;
}

static std::uint32_t
getStartDate(ReadView const& view)
{
    return view.header().closeTime.time_since_epoch().count();
}

TER
LoanSet::preclaim(PreclaimContext const& ctx)
{
    auto const& tx = ctx.tx;
    auto const interval = ctx.tx.at(~sfPaymentInterval).value_or(kDefaultPaymentInterval);
    auto const total = ctx.tx.at(~sfPaymentTotal).value_or(kDefaultPaymentTotal);

    {
        // Check for numeric overflow of the schedule before we load any
        // objects. The Grace Period for the last payment ends at:
        //     startDate + (paymentInterval * paymentTotal) + gracePeriod.
        // If that value is larger than "maxTime", the value
        // overflows, and we kill the transaction.
        using TimeType = decltype(sfNextPaymentDueDate)::type::value_type;
        static_assert(std::is_same_v<TimeType, std::uint32_t>);
        constexpr TimeType kMaxTime = std::numeric_limits<TimeType>::max();
        static_assert(kMaxTime == 4'294'967'295);

        auto const timeAvailable = kMaxTime - getStartDate(ctx.view);
        auto const grace = ctx.tx.at(~sfGracePeriod).value_or(kDefaultGracePeriod);

        // The grace period can't be larger than the interval. Check it first,
        // mostly so that unit tests can test that specific case.
        if (grace > timeAvailable)
        {
            JLOG(ctx.j.warn()) << "Grace period exceeds protocol time limit.";
            return tecKILLED;
        }

        if (interval > timeAvailable)
        {
            JLOG(ctx.j.warn()) << "Payment interval exceeds protocol time limit.";
            return tecKILLED;
        }

        if (total > timeAvailable)
        {
            JLOG(ctx.j.warn()) << "Payment total exceeds protocol time limit.";
            return tecKILLED;
        }

        auto const timeLastPayment = timeAvailable - grace;

        if (timeLastPayment / interval < total)
        {
            JLOG(ctx.j.warn()) << "Last payment due date, or grace period for "
                                  "last payment exceeds protocol time limit.";
            return tecKILLED;
        }
    }

    auto const account = tx[sfAccount];
    auto const brokerID = tx[sfLoanBrokerID];

    auto const brokerSle = ctx.view.read(keylet::loanBroker(brokerID));
    if (!brokerSle)
    {
        // This can only be hit if there's a counterparty specified, otherwise
        // it'll fail in the signature check
        JLOG(ctx.j.warn()) << "LoanBroker does not exist.";
        return tecNO_ENTRY;
    }
    auto const brokerOwner = brokerSle->at(sfOwner);
    auto const counterparty = tx[~sfCounterparty].value_or(brokerOwner);
    if (account != brokerOwner && counterparty != brokerOwner)
    {
        JLOG(ctx.j.warn()) << "Neither Account nor Counterparty are the owner "
                              "of the LoanBroker.";
        return tecNO_PERMISSION;
    }
    auto const brokerPseudo = brokerSle->at(sfAccount);

    auto const borrower = counterparty == brokerOwner ? account : counterparty;
    // A Batch verifies its BatchSigners before any inner applies, so an earlier inner of a
    // tfIndependent Batch can delete the Borrower.
    if (auto const borrowerSle = ctx.view.read(keylet::account(borrower)); !borrowerSle)
    {
        JLOG(ctx.j.warn()) << "Borrower does not exist.";
        return terNO_ACCOUNT;
    }

    if (auto const ter = checkCollateral(ctx.view, tx, brokerSle, borrower, ctx.j))
        return ter;

    auto const vault = ctx.view.read(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vault)  // LCOV_EXCL_LINE
    {
        // Should be impossible
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    auto const vaultVersion = getVaultVersion(vault);

    if (ctx.view.rules().enabled(featureLendingProtocolV1_1))
    {
        auto const phase = getVaultPhase(ctx.view, vault);
        if (phase == VaultPhase::Subscription)
        {
            JLOG(ctx.j.warn()) << "Vault is still in the subscription phase.";
            return tecTOO_SOON;
        }
        if (phase == VaultPhase::Redemption)
        {
            JLOG(ctx.j.warn()) << "Vault has entered the redemption phase.";
            return tecEXPIRED;
        }
        if (phase == VaultPhase::Investment)
        {
            auto const finalPayment =
                std::uint64_t{getStartDate(ctx.view)} + (std::uint64_t{interval} * total);
            if (finalPayment + kLoanRedemptionBuffer > vault->at(sfRedemptionDate))
            {
                JLOG(ctx.j.warn())
                    << "Final loan payment date is fewer than " << kLoanRedemptionBuffer
                    << " seconds before the vault's redemption date.";
                return tecNO_PERMISSION;
            }
        }
    }

    // Instant interest recognition credits interestDue into AssetsTotal, so a vault
    // already at AssetsMaximum cannot take another loan. Cash-basis origination
    // does not change AssetsTotal (see cash_basis::loanOriginationDeltas), so
    // this leftover instant-recognition gate must not apply there.
    if (vaultVersion < VaultVersion::CashBasis && vault->at(sfAssetsMaximum) != 0 &&
        vault->at(sfAssetsTotal) >= vault->at(sfAssetsMaximum))
    {
        JLOG(ctx.j.warn()) << "Vault at maximum assets limit. Can't add another loan.";
        return tecLIMIT_EXCEEDED;
    }

    if (vaultVersion == VaultVersion::FixedPrecision)
    {
        // Reject origination if the Vault is already coarsened.
        if (getVaultScale(vault) != getVaultBaseScale(vault))
        {
            JLOG(ctx.j.warn()) << "FixedPrecision Vault is already coarsened; no further loans can "
                                  "be originated until it returns to its base scale.";
            return tecLIMIT_EXCEEDED;
        }
    }

    Asset const asset = vault->at(sfAsset);

    auto const vaultPseudo = vault->at(sfAccount);

    // Check that relevant values can be represented as the vault asset type.
    // This check is almost duplicated in doApply, but that check is done after
    // the overall loan scale is known. This is mostly only relevant for
    // integral (non-IOU) types. fixCleanup3_5_0 also rejects out-of-range
    // values, e.g. XRP above STAmount::kMaxNativeN, which would otherwise throw.
    bool const fix350Enabled = ctx.view.rules().enabled(fixCleanup3_5_0);
    // Whether value converts to an amount of asset unchanged.
    auto const exact = [&asset](Number const& value) { return STAmount{asset, value} == value; };
    for (auto const& field : getValueFields())
    {
        if (auto const value = tx[field];
            value && ((fix350Enabled && !isRepresentable(asset, *value)) || !exact(*value)))
        {
            JLOG(ctx.j.warn()) << field.f->getName() << " (" << *value
                               << ") can not be represented as a(n) " << to_string(asset) << ".";
            return tecPRECISION_LOSS;
        }
    }

    // canAddHolding is an issuer-level check (DefaultRipple for IOU,
    // lsfMPTCanTransfer for MPT); neither overload looks at the
    // destination, so the holdingExists() clauses only decide whether a
    // create path is reachable at all. It always runs before
    // fixCleanup3_4_0: IOU addEmptyHolding checks DefaultRipple ahead of
    // the existing-line case, so only preclaim can turn an existing line
    // under a cleared DefaultRipple into terNO_RIPPLE rather than
    // tecINTERNAL. After the amendment an existing line short-circuits to
    // tecDUPLICATE, which doApply ignores, so run the check only when the
    // borrower lacks a holding, or the origination fee is nonzero and the
    // broker owner lacks one.
    auto const originationFee = tx[~sfLoanOriginationFee].value_or(0);
    if (!ctx.view.rules().enabled(fixCleanup3_4_0) || !holdingExists(ctx.view, borrower, asset) ||
        (originationFee != beast::kZero && !holdingExists(ctx.view, brokerOwner, asset)))
    {
        if (auto const ter = canAddHolding(ctx.view, asset))
            return ter;
    }

    // vaultPseudo is going to send funds, so it can't be frozen.
    if (auto const ret = checkFrozen(ctx.view, vaultPseudo, asset))
    {
        JLOG(ctx.j.warn()) << "Vault pseudo-account is frozen.";
        return ret;
    }

    // brokerPseudo is the fallback account to receive LoanPay fees, even if the
    // broker owner is unable to accept them. Don't create the loan if it is
    // deep frozen.
    if (auto const ret = checkDeepFrozen(ctx.view, brokerPseudo, asset))
    {
        JLOG(ctx.j.warn()) << "Broker pseudo-account is frozen.";
        return ret;
    }

    // borrower is eventually going to have to pay back the loan, so it can't be
    // frozen now. It is also going to receive funds, so it can't be deep
    // frozen, but being frozen is a prerequisite for being deep frozen, so
    // checking the one is sufficient.
    if (auto const ret = checkFrozen(ctx.view, borrower, asset))
    {
        JLOG(ctx.j.warn()) << "Borrower account is frozen.";
        return ret;
    }
    // brokerOwner is going to receive funds if there's an origination fee, so
    // it can't be deep frozen
    if (auto const ret = checkDeepFrozen(ctx.view, brokerOwner, asset))
    {
        JLOG(ctx.j.warn()) << "Broker owner account is frozen.";
        return ret;
    }

    if (tx.isFlag(tfLoanLease))
    {
        // A lease loan pays account reserves, which are XRP.
        if (!asset.native())
        {
            JLOG(ctx.j.warn()) << "A lease loan needs an XRP vault.";
            return tecWRONG_ASSET;
        }
        // The lease must hold at least one account reserve.
        Number const held = tx[sfPrincipalRequested] - tx[~sfLoanOriginationFee].value_or(Number{});
        if (held < Number{ctx.view.fees().reserve.drops()})
        {
            JLOG(ctx.j.warn()) << "A lease loan must hold at least one base reserve.";
            return tecINSUFFICIENT_RESERVE;
        }
    }

    return tesSUCCESS;
}

TER
LoanSet::doApply()
{
    auto const& tx = ctx_.tx;
    auto& view = ctx_.view();

    auto const brokerID = tx[sfLoanBrokerID];

    auto const brokerSle = view.peek(keylet::loanBroker(brokerID));
    if (!brokerSle)            // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const brokerOwner = brokerSle->at(sfOwner);
    auto const brokerOwnerSle = view.peek(keylet::account(brokerOwner));
    if (!brokerOwnerSle)       // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const vaultSle = view.peek(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)             // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const vaultPseudo = vaultSle->at(sfAccount);
    Asset const vaultAsset = vaultSle->at(sfAsset);
    auto const vaultVersion = getVaultVersion(vaultSle);

    auto const counterparty = tx[~sfCounterparty].value_or(brokerOwner);
    auto const borrower = counterparty == brokerOwner ? accountID_ : counterparty;
    auto const borrowerSle = view.peek(keylet::account(borrower));
    if (!borrowerSle)          // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const brokerPseudo = brokerSle->at(sfAccount);
    auto const brokerPseudoSle = view.peek(keylet::account(brokerPseudo));
    if (!brokerPseudoSle)      // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    if (brokerSle->isFlag(lsfLoanBrokerPrivate))
    {
        auto const domainID = brokerSle->at(~sfDomainID);
        if (!domainID)
        {
            JLOG(j_.warn()) << "Private LoanBroker must have a DomainID.";
            return tecNO_AUTH;
        }
        if (auto const ter = verifyValidDomain(view, borrower, *domainID, j_); !isTesSuccess(ter))
        {
            if (ter == tecNO_PERMISSION)
            {
                JLOG(j_.warn()) << "Borrower is not a member of the LoanBroker's domain.";
                return tecNO_AUTH;
            }
            return ter;
        }
    }

    auto const principalRequested = tx[sfPrincipalRequested];

    auto vaultAvailableProxy = vaultSle->at(sfAssetsAvailable);
    auto vaultTotalProxy = vaultSle->at(sfAssetsTotal);
    // For Legacy/CashBasis, getVaultBaseScale falls through to getVaultScale.
    auto const vaultScale = getVaultBaseScale(vaultSle);
    if (vaultAvailableProxy < principalRequested)
    {
        JLOG(j_.warn()) << "Insufficient assets available in the Vault to fund the loan.";
        return tecINSUFFICIENT_FUNDS;
    }

    TenthBips32 const interestRate{tx[~sfInterestRate].value_or(0)};

    auto const paymentInterval = tx[~sfPaymentInterval].value_or(kDefaultPaymentInterval);
    auto const paymentTotal = tx[~sfPaymentTotal].value_or(kDefaultPaymentTotal);

    auto const properties = computeLoanProperties(
        view.rules(),
        vaultAsset,
        principalRequested,
        interestRate,
        paymentInterval,
        paymentTotal,
        TenthBips16{brokerSle->at(sfManagementFeeRate)},
        vaultScale);

    LoanState const state = constructLoanState(
        properties.loanState.valueOutstanding,
        principalRequested,
        properties.loanState.managementFeeDue);

    XRPL_ASSERT_PARTS(
        *vaultSle->at(sfAssetsMaximum) == 0 || vaultVersion >= VaultVersion::CashBasis ||
            *vaultSle->at(sfAssetsMaximum) > *vaultTotalProxy,
        "xrpl::LoanSet::doApply",
        "instant-recognition vault is below maximum limit");

    if (loanOriginationExceedsVaultMaximum(vaultSle, vaultTotalProxy, state.interestDue))
    {
        JLOG(j_.warn()) << "Loan would exceed the maximum assets of the vault";
        return tecLIMIT_EXCEEDED;
    }
    // Check that relevant values won't lose precision. This is mostly only
    // relevant for IOU assets.
    for (auto const& field : getValueFields())
    {
        if (auto const value = tx[field];
            value && !isRounded(vaultAsset, *value, properties.loanScale))
        {
            JLOG(j_.warn()) << field.f->getName() << " (" << *value
                            << ") has too much precision. Total loan value is "
                            << properties.loanState.valueOutstanding << " with a scale of "
                            << properties.loanScale;
            return tecPRECISION_LOSS;
        }
    }

    if (auto const ret = checkLoanGuards(
            vaultAsset,
            principalRequested,
            interestRate != beast::kZero,
            paymentTotal,
            properties,
            j_))
        return ret;

    // Check that the other computed values are valid
    // LCOV_EXCL_START
    if (properties.loanState.managementFeeDue < 0 || properties.loanState.valueOutstanding <= 0 ||
        properties.periodicPayment <= 0)
    {
        JLOG(j_.warn()) << "Computed loan properties are invalid. Does not compute."
                        << " Management fee: " << properties.loanState.managementFeeDue
                        << ". Total Value: " << properties.loanState.valueOutstanding
                        << ". PeriodicPayment: " << properties.periodicPayment;
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (vaultVersion == VaultVersion::FixedPrecision)
    {
        // Reject origination if this loan's interest would grow the Vault past its Open-zone
        // capacity.
        if (vaultOpenZoneCapacity(vaultSle, state.interestDue) > getVaultOpenLimit(vaultSle))
        {
            JLOG(j_.warn()) << "Loan interest would exceed the FixedPrecision Vault's Open zone.";
            return tecLIMIT_EXCEEDED;
        }
        XRPL_ASSERT(
            properties.loanScale == getVaultBaseScale(vaultSle),
            "xrpl::LoanSet::doApply : FixedPrecision loan uses Vault base scale");
    }

    auto const originationFee = tx[~sfLoanOriginationFee].value_or(Number{});

    auto const loanAssetsToBorrower = principalRequested - originationFee;

    auto const [assetsTotalDelta, debtTotalDelta] =
        loanOriginationDeltas(vaultSle, principalRequested, state.interestDue);
    auto const newDebtTotal = brokerSle->at(sfDebtTotal) + debtTotalDelta;
    if (auto const debtMaximum = brokerSle->at(sfDebtMaximum);
        debtMaximum != 0 && debtMaximum < newDebtTotal)
    {
        JLOG(j_.warn()) << "Loan would exceed the maximum debt limit of the LoanBroker.";
        return tecLIMIT_EXCEEDED;
    }
    TenthBips32 const coverRateMinimum{brokerSle->at(sfCoverRateMinimum)};
    {
        auto const minCover = [&] {
            if (ctx_.view().rules().enabled(fixCleanup3_2_0))
            {
                return minimumBrokerCover(newDebtTotal, coverRateMinimum, vaultSle);
            }

            // Round the minimum required cover up to be conservative. This ensures
            // CoverAvailable never drops below the theoretical minimum, protecting
            // the broker's solvency.
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            return tenthBipsOfValue(newDebtTotal, coverRateMinimum);
        }();
        if (brokerSle->at(sfCoverAvailable) < minCover)
        {
            JLOG(j_.warn()) << "Insufficient first-loss capital to cover the loan.";
            return tecINSUFFICIENT_FUNDS;
        }
    }

    // A lease loan also has its lease account, which the borrower carries.
    bool const isLease = tx.isFlag(tfLoanLease);
    increaseOwnerCount(view, borrowerSle, {}, isLease ? 2 : 1, j_);

    auto const collateral = tx[~sfCollateralAmount];
    {
        auto const balance =
            accountID_ == borrower ? preFeeBalance_ : borrowerSle->getFieldAmount(sfBalance).xrp();
        // XRP collateral leaves the Borrower's balance, which must still meet the reserve, or the
        // fee when the Borrower paid it, as a Payment's source must.
        auto const collateralXrp =
            collateral && collateral->native() ? collateral->xrp() : XRPAmount{0};
        auto const reserve = accountReserve(view, borrowerSle, j_);
        bool const borrowerPaysFee = accountID_ == borrower && tx.getFeePayerID() == accountID_;
        auto const minimum =
            borrowerPaysFee ? std::max(reserve, tx.getFieldAmount(sfFee).xrp()) : reserve;
        if (balance < minimum + collateralXrp)
            return tecINSUFFICIENT_RESERVE;
    }

    // Account for the origination fee using two payments
    //
    // 1. Transfer loanAssetsAvailable (principalRequested - originationFee)
    // from vault pseudo-account to the borrower.
    // Create a holding for the borrower if one does not already exist.

    XRPL_ASSERT_PARTS(
        borrower == accountID_ || borrower == counterparty,
        "xrpl::LoanSet::doApply",
        "borrower signed transaction");
    auto const applyViewContext = ctx_.getApplyViewContext();
    if (auto const ter = addEmptyHolding(
            applyViewContext, borrower, borrowerSle->at(sfBalance).value().xrp(), vaultAsset, j_);
        ter && ter != tecDUPLICATE)
    {
        // ignore tecDUPLICATE. That means the holding already exists, and
        // is fine here
        return ter;
    }

    if (auto const ter = requireAuth(view, vaultAsset, borrower, AuthType::StrongAuth))
        return ter;

    // 2. Transfer originationFee, if any, from vault pseudo-account to
    // LoanBroker owner.
    if (originationFee != beast::kZero)
    {
        // Create the holding if it doesn't already exist (necessary for MPTs).
        // The owner may have deleted their MPT / line at some point.
        XRPL_ASSERT_PARTS(
            brokerOwner == accountID_ || brokerOwner == counterparty,
            "xrpl::LoanSet::doApply",
            "broker owner signed transaction");

        if (auto const ter = addEmptyHolding(
                applyViewContext,
                brokerOwner,
                brokerOwnerSle->at(sfBalance).value().xrp(),
                vaultAsset,
                j_);
            ter && ter != tecDUPLICATE)
        {
            // ignore tecDUPLICATE. That means the holding already exists,
            // and is fine here
            return ter;
        }
    }

    if (auto const ter = requireAuth(view, vaultAsset, brokerOwner, AuthType::StrongAuth))
        return ter;

    // Get shortcuts to the loan property values
    auto const startDate = getStartDate(view);
    auto loanSequenceProxy = brokerSle->at(sfLoanSequence);

    // Create the loan
    auto loan =
        std::make_shared<SLE>(keylet::loan(brokerID, SeqProxy::rawSequence(*loanSequenceProxy)));

    // A lease loan keeps its principal on its own pseudo-account, the lease
    // account, which sponsors the reserves of the accounts the lease creates.
    AccountID principalReceiver = borrower;
    if (isLease)
    {
        auto const leaseAccount = createPseudoAccount(view, loan->key(), sfLoanID);
        if (!leaseAccount)
            return leaseAccount.error();
        principalReceiver = (*leaseAccount)->at(sfAccount);
        loan->setFlag(lsfLoanLease);
        loan->at(~sfAccount) = principalReceiver;
    }

    // The Vault pseudo-account holds AssetsAvailable, at least the principal, and both
    // holdings exist and are authorized above.
    // LCOV_EXCL_START
    if (auto const ter = accountSendMulti(
            view,
            vaultPseudo,
            vaultAsset,
            {{principalReceiver, loanAssetsToBorrower}, {brokerOwner, originationFee}},
            j_,
            WaiveTransferFee::Yes))
        return ter;
    // LCOV_EXCL_STOP

    // Prevent copy/paste errors
    auto const setLoanField = [&loan, &tx](auto const& field, std::uint32_t const defValue = 0) {
        // at() is smart enough to unseat a default field set to the default
        // value
        loan->at(field) = tx[field].value_or(defValue);
    };

    // Set required and fixed tx fields
    loan->at(sfLoanScale) = properties.loanScale;
    loan->at(sfStartDate) = startDate;
    loan->at(sfPaymentInterval) = paymentInterval;
    loan->at(sfLoanSequence) = *loanSequenceProxy;
    loan->at(sfLoanBrokerID) = brokerID;
    loan->at(sfBorrower) = borrower;
    // Set all other transaction fields directly from the transaction
    if (tx.isFlag(tfLoanOverpayment))
        loan->setFlag(lsfLoanOverpayment);
    setLoanField(~sfLoanOriginationFee);
    setLoanField(~sfLoanServiceFee);
    setLoanField(~sfLatePaymentFee);
    setLoanField(~sfClosePaymentFee);
    setLoanField(~sfOverpaymentFee);
    setLoanField(~sfInterestRate);
    setLoanField(~sfLateInterestRate);
    setLoanField(~sfCloseInterestRate);
    setLoanField(~sfOverpaymentInterestRate);
    setLoanField(~sfGracePeriod, kDefaultGracePeriod);
    // Set dynamic / computed fields to their initial values
    loan->at(sfPrincipalOutstanding) = principalRequested;
    loan->at(sfPeriodicPayment) = properties.periodicPayment;
    loan->at(sfTotalValueOutstanding) = properties.loanState.valueOutstanding;
    loan->at(sfManagementFeeOutstanding) = properties.loanState.managementFeeDue;
    loan->at(sfPreviousPaymentDueDate) = 0;
    loan->at(sfNextPaymentDueDate) = startDate + paymentInterval;
    loan->at(sfPaymentRemaining) = paymentTotal;

    // An accrual vault recognizes this loan's interest over its life rather than
    // at origination: start the loan's own clock and take on its budget and
    // rate. AssetsTotal is untouched here: nothing has been earned yet.
    if (view.rules().enabled(featureVaultContinuousAccrual) &&
        getAccountingMethod(vaultSle) == kVaultAccountingAccrual)
    {
        loan->at(sfLastAccrualTime) = view.parentCloseTime().time_since_epoch().count();
        vaultSle->at(sfUnearnedInterest) += state.interestDue;
        adjustAccrualRate(view, vaultSle, loanAccrualRate(loan, brokerSle));
    }

    // The collateral the Loan records must keep LTV(priceLow) after disbursement within
    // sfLTVInitial.
    if (collateral)
    {
        auto const price = collateralPrice(view, brokerSle, vaultAsset);
        if (!price)
            return price.error();
        // Preclaim's canPostCollateral checked the Borrower can post the collateral, and the
        // reserve check above that XRP collateral is left after the fee.
        // LCOV_EXCL_START
        if (auto const ter =
                loanCollateralTransfer(view, loan, brokerSle, borrower, *collateral, true, j_))
            return ter;
        // LCOV_EXCL_STOP
        Number const debt = loanCollateralDebt(view, loan, brokerSle, vaultAsset);
        if (loanLTVAbove(
                debt,
                loan->at(sfCollateralAmount),
                price->low,
                TenthBips32{brokerSle->at(sfLTVInitial)}))
        {
            JLOG(j_.warn()) << "Collateral leaves the loan above its initial loan-to-value.";
            return tecINSUFFICIENT_COLLATERAL;
        }
    }

    view.insert(loan);

    // Update the balances in the vault
    if (vaultVersion == VaultVersion::FixedPrecision)
    {
        // AssetsAvailable covers the principal and LossUnrealized is unchanged.
        // LCOV_EXCL_START
        if (auto const ter = adjustVaultBalances(
                vaultSle,
                {
                    .cash = -STAmount{vaultAsset, principalRequested},
                    .deployed = debtTotalDelta,
                    .yield = state.interestDue,
                },
                j_);
            !isTesSuccess(ter))
            return ter;
        // LCOV_EXCL_STOP
    }
    else
    {
        vaultAvailableProxy -= principalRequested;
        vaultTotalProxy += assetsTotalDelta;
    }
    XRPL_ASSERT_PARTS(
        *vaultAvailableProxy <= *vaultTotalProxy,
        "xrpl::LoanSet::doApply",
        "assets available must not be greater than assets outstanding");
    view.update(vaultSle);

    // Update the balances in the loan broker
    adjustBrokerDebtTotal(brokerSle, vaultSle, debtTotalDelta, vaultScale);
    adjustLoanBrokerOwnerCount(view, brokerSle, 1, j_);
    loanSequenceProxy += 1;
    // The sequence should be extremely unlikely to roll over, but fail if it
    // does
    // Wrapping needs 2^32 Loans from one LoanBroker.
    // LCOV_EXCL_START
    if (loanSequenceProxy == 0)
        return tecMAX_SEQUENCE_REACHED;
    // LCOV_EXCL_STOP
    view.update(brokerSle);

    // Put the loan into the pseudo-account's directory
    // dirLink fails only on a directory at its maximum page count.
    // LCOV_EXCL_START
    if (auto const ter = dirLink(view, brokerPseudo, loan, sfLoanBrokerNode))
        return ter;
    // Borrower is the owner of the loan
    if (auto const ter = dirLink(view, borrower, loan, sfOwnerNode))
        return ter;
    // LCOV_EXCL_STOP

    associateAsset(*vaultSle, vaultAsset);
    associateAsset(*brokerSle, vaultAsset);
    associateAsset(*loan, vaultAsset);

    return tesSUCCESS;
}

void
LoanSet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanSet::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
