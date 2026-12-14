#include <xrpl/tx/transactors/lending/LoanSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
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

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

namespace xrpl {

bool
LoanSet::checkExtraFeatures(PreflightContext const& ctx)
{
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

std::uint32_t
LoanSet::getFlagsMask(PreflightContext const& ctx)
{
    return tfLoanSetMask;
}

NotTEC
LoanSet::preflight(PreflightContext const& ctx)
{
    using namespace lending;

    auto const& tx = ctx.tx;

    if (tx.isFieldPresent(sfSponsorFlags) && isReserveSponsored(tx))
    {
        JLOG(ctx.j.debug()) << "LoanSet: reserve sponsorship is not allowed.";
        return temINVALID_FLAG;
    }

    // Special case for Batch inner transactions
    if (tx.isFlag(tfInnerBatchTxn) && ctx.rules.enabled(featureBatchV1_1) &&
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
        if (auto const ret = xrpl::detail::preflightCheckSigningKeys(
                *counterPartySig, ctx.rules, ctx.j, !tx.isFlag(tfInnerBatchTxn)))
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

    // When the overpayment interest and fee together take the whole overpayment, no part of it
    // can reduce principal, so LoanPay would silently skip every overpayment. Both rates are
    // range-checked above, so the sum cannot overflow.
    if (ctx.rules.enabled(fixCleanup3_5_0) && tx.isFlag(tfLoanOverpayment) &&
        tx[~sfOverpaymentInterestRate].value_or(0) + tx[~sfOverpaymentFee].value_or(0) >=
            percentageToTenthBips(100).value())
    {
        JLOG(ctx.j.debug()) << "LoanSet: OverpaymentInterestRate plus OverpaymentFee must be "
                               "below 100% when tfLoanOverpayment is set.";
        return temINVALID;
    }

    if (auto const paymentTotal = tx[~sfPaymentTotal]; paymentTotal && *paymentTotal <= 0)
        return temINVALID;

    auto const paymentInterval = tx[~sfPaymentInterval];
    if (!validNumericMinimum(paymentInterval, kMinLoanPaymentInterval))
        return temINVALID;
    // The grace period is between its minimum and the payment interval.
    if (auto const gracePeriod = tx[~sfGracePeriod]; !validNumericRange(
            gracePeriod,
            paymentInterval.value_or(LoanSet::kDefaultPaymentInterval),
            kMinLoanGracePeriod))
    {
        return temINVALID;
    }

    if (auto const brokerID = ctx.tx[~sfLoanBrokerID]; brokerID && *brokerID == beast::kZero)
        return temINVALID;

    // Copied from preflight2. This must stay the last check: for a simulated transaction the
    // helper returns tesSUCCESS, which ends preflight here.
    if (counterPartySig)
    {
        if (auto const ret =
                xrpl::detail::preflightCheckSimulateKeys(ctx.flags, *counterPartySig, ctx.j))
            return *ret;
    }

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
    {
        // No Counterparty and no LoanBroker to take the owner from, so there is no account to
        // check the CounterpartySignature against. That depends on the ledger and is not a
        // malformed transaction: preclaim reports the missing LoanBroker.
        if (ctx.view.rules().enabled(fixLendingProtocolV1_2))
            return tesSUCCESS;
        return temBAD_SIGNER;
    }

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

// Returns the StartDate of a loan created in the given view. preclaim and
// doApply both call this, so preclaim checks the schedule that doApply stores.
//
// With fixLendingProtocolV1_2 the StartDate is the close time of the parent
// ledger, the clock LoanPay and LoanManage use for interest, lateness and
// default. The loan then accrues interest from the ledger it is created in.
//
// Before the fix it is the close time in the header of the ledger being
// applied to, which no payment can accrue from: the next ledger's parent close
// time is that same value, so the last ledger interval before a payment was
// never charged. That header value also differs between views. The open ledger
// still carries its parent's close time, while a ledger being built adds one
// close time resolution to it. A schedule within one resolution of a limit can
// therefore succeed in the open ledger and fail when it closes.
static std::uint32_t
getStartDate(ReadView const& view)
{
    if (view.rules().enabled(fixLendingProtocolV1_2))
        return view.parentCloseTime().time_since_epoch().count();
    return view.header().closeTime.time_since_epoch().count();
}

TER
LoanSet::preclaim(PreclaimContext const& ctx)
{
    auto const& tx = ctx.tx;
    auto const interval = ctx.tx.at(~sfPaymentInterval).value_or(kDefaultPaymentInterval);
    auto const total = ctx.tx.at(~sfPaymentTotal).value_or(kDefaultPaymentTotal);
    auto const grace = ctx.tx.at(~sfGracePeriod).value_or(kDefaultGracePeriod);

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
        // Before fixLendingProtocolV1_2 this can only be hit if there's a counterparty
        // specified, otherwise it fails in the signature check.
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
    if (auto const borrowerSle = ctx.view.read(keylet::account(borrower)); !borrowerSle)
    {
        // It may not be possible to hit this case, because it'll fail the
        // signature check with terNO_ACCOUNT.
        JLOG(ctx.j.warn()) << "Borrower does not exist.";
        return terNO_ACCOUNT;
    }

    auto const vault = ctx.view.read(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vault)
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
            if (!isValidClosedEndedLoanSchedule(
                    ctx.view.rules(),
                    getStartDate(ctx.view),
                    interval,
                    total,
                    grace,
                    vault->at(sfRedemptionDate)))
            {
                JLOG(ctx.j.warn())
                    << "Loan schedule ends too close to the vault's redemption date.";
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
    for (auto const& field : getValueFields())
    {
        if (auto const value = tx[field]; value &&
            ((fix350Enabled && !isRepresentable(asset, *value)) ||
             STAmount{asset, *value} != *value))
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
    // It also holds the First-Loss Capital, so under fixLendingProtocolV1_2
    // it can't be frozen at all, the same as vaultPseudo.
    if (auto const ret = ctx.view.rules().enabled(fixLendingProtocolV1_2)
            ? checkFrozen(ctx.view, brokerPseudo, asset)
            : checkDeepFrozen(ctx.view, brokerPseudo, asset))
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
    // it can't be deep frozen. Under fixLendingProtocolV1_2 it can't be frozen
    // at all: every party to a new loan must be in good standing.
    if (auto const ret = ctx.view.rules().enabled(fixLendingProtocolV1_2)
            ? checkFrozen(ctx.view, brokerOwner, asset)
            : checkDeepFrozen(ctx.view, brokerOwner, asset))
    {
        JLOG(ctx.j.warn()) << "Broker owner account is frozen.";
        return ret;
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
    if (!brokerSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const brokerOwner = brokerSle->at(sfOwner);
    auto const brokerOwnerSle = view.peek(keylet::account(brokerOwner));
    if (!brokerOwnerSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const vaultSle = view.peek(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const vaultPseudo = vaultSle->at(sfAccount);
    Asset const vaultAsset = vaultSle->at(sfAsset);
    auto const vaultVersion = getVaultVersion(vaultSle);

    auto const counterparty = tx[~sfCounterparty].value_or(brokerOwner);
    auto const borrower = counterparty == brokerOwner ? accountID_ : counterparty;
    auto const borrowerSle = view.peek(keylet::account(borrower));
    if (!borrowerSle)
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    auto const brokerPseudo = brokerSle->at(sfAccount);
    auto const brokerPseudoSle = view.peek(keylet::account(brokerPseudo));
    if (!brokerPseudoSle)
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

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

    // computeLoanProperties rounds the loan's total value, principal plus
    // interest, to the vault asset, and throws if it is past the largest
    // amount the asset is able to hold. Pre-fixLendingProtocolV1_2 that is
    // tefEXCEPTION.
    auto const maybeProperties = computeIfRepresentable(view.rules(), [&] {
        return computeLoanProperties(
            view.rules(),
            vaultAsset,
            principalRequested,
            interestRate,
            paymentInterval,
            paymentTotal,
            TenthBips16{brokerSle->at(sfManagementFeeRate)},
            vaultScale);
    });
    if (!maybeProperties)
    {
        JLOG(j_.warn()) << "Loan total value does not fit the vault asset.";
        return tecLIMIT_EXCEEDED;
    }
    LoanProperties const& properties = *maybeProperties;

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

    // fixLendingProtocolV1_2: LoanSet and LoanPay hold every payment to fitsAtLoanScale.
    if (view.rules().enabled(fixLendingProtocolV1_2))
    {
        // A payment must not be pushed past the size limit by amounts that are fixed when the
        // loan is created: the fees and the close interest. Interest that depends on time, such
        // as the accrued interest of a full payment or late interest, is not bounded here. For an
        // IOU it can push a payment slightly past the limit, which only costs rounding. For XRP
        // and MPT a late payment that late interest pushes past the largest amount of the asset
        // can not be made, and the loan can then only be defaulted.
        auto const serviceFee = tx[~sfLoanServiceFee].value_or(Number{});
        auto const lateFee = tx[~sfLatePaymentFee].value_or(Number{});
        auto const closeFee = tx[~sfClosePaymentFee].value_or(Number{});

        // A late payment carries the installment and both fixed fees. With several installments
        // the last one can be one loan unit larger than the rounded periodic payment. A single
        // installment is the loan's whole value, which is never more than that payment.
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        Number const roundedPeriodicPayment =
            roundPeriodicPayment(vaultAsset, properties.periodicPayment, properties.loanScale);
        Number const largestInstallment = paymentTotal == 1
            ? roundedPeriodicPayment
            : roundedPeriodicPayment + Number{1, properties.loanScale};
        if ((serviceFee != beast::kZero || lateFee != beast::kZero) &&
            !fitsAtLoanScale(
                vaultAsset, largestInstallment + serviceFee + lateFee, properties.loanScale))
        {
            JLOG(j_.warn()) << "LoanServiceFee and LatePaymentFee are too large for the loan.";
            return tecPRECISION_LOSS;
        }

        // A full payment carries the principal, the close interest and the close fee. The close
        // interest counts with or without a close fee. A loan with a single installment can not
        // be paid in full, so neither is ever charged.
        if (paymentTotal > 1)
        {
            TenthBips32 const closeInterestRate{tx[~sfCloseInterestRate].value_or(0)};
            if (!fitsAtLoanScale(
                    vaultAsset,
                    principalRequested + tenthBipsOfValue(principalRequested, closeInterestRate) +
                        closeFee,
                    properties.loanScale))
            {
                JLOG(j_.warn())
                    << "ClosePaymentFee and the close interest are too large for the loan.";
                return tecPRECISION_LOSS;
            }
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
    if (properties.loanState.managementFeeDue < 0 || properties.loanState.valueOutstanding <= 0 ||
        properties.periodicPayment <= 0)
    {
        // LCOV_EXCL_START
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
    // On a Legacy Vault DebtTotal counts the interest of every loan, so it can
    // pass the largest amount the asset is able to hold while each loan's own
    // value still fits. The minimum cover is at most DebtTotal, so it fits
    // too once this passes. Pre-fixLendingProtocolV1_2 that throws later, as
    // tefEXCEPTION.
    if (view.rules().enabled(fixLendingProtocolV1_2) && !isRepresentable(vaultAsset, newDebtTotal))
    {
        JLOG(j_.warn()) << "LoanBroker debt total does not fit the vault asset.";
        return tecLIMIT_EXCEEDED;
    }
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

    increaseOwnerCount(view, borrowerSle, {}, 1, j_);

    {
        auto const balance =
            accountID_ == borrower ? preFeeBalance_ : borrowerSle->at(sfBalance).value().xrp();
        if (balance < accountReserve(view, borrowerSle, j_))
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

    if (auto const ter = accountSendMulti(
            view,
            vaultPseudo,
            vaultAsset,
            {{borrower, loanAssetsToBorrower}, {brokerOwner, originationFee}},
            j_,
            WaiveTransferFee::Yes))
        return ter;

    // Get shortcuts to the loan property values
    auto const startDate = getStartDate(view);
    auto loanSequenceProxy = brokerSle->at(sfLoanSequence);

    // Create the loan
    auto loan =
        std::make_shared<SLE>(keylet::loan(brokerID, SeqProxy::rawSequence(*loanSequenceProxy)));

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
    view.insert(loan);

    // Count the loan on its MPT asset, so that the issuance stays until the loan is paid off
    // or defaulted.
    if (auto const countedIssue = loanCountedIssue(view.rules(), vaultSle))
    {
        if (auto const ter = addIssuanceReference(view, *countedIssue); !isTesSuccess(ter))
            return ter;  // LCOV_EXCL_LINE
    }

    // Update the balances in the vault
    if (vaultVersion == VaultVersion::FixedPrecision)
    {
        if (auto const ter = adjustVaultBalances(
                vaultSle,
                {
                    .cash = -STAmount{vaultAsset, principalRequested},
                    .deployed = debtTotalDelta,
                    .yield = state.interestDue,
                },
                j_);
            !isTesSuccess(ter))
            return ter;  // LCOV_EXCL_LINE
    }
    else
    {
        // A Legacy Vault adds the loan's interest to AssetsTotal, which can
        // take it past the largest amount the asset is able to hold.
        // Pre-fixLendingProtocolV1_2 that throws later, as tefEXCEPTION.
        if (view.rules().enabled(fixLendingProtocolV1_2) &&
            !isRepresentable(vaultAsset, *vaultTotalProxy + assetsTotalDelta))
            return tecLIMIT_EXCEEDED;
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
    if (loanSequenceProxy == 0)
        return tecMAX_SEQUENCE_REACHED;
    view.update(brokerSle);

    // Put the loan into the pseudo-account's directory
    if (auto const ter = dirLink(view, brokerPseudo, loan, sfLoanBrokerNode))
        return ter;
    // Borrower is the owner of the loan
    if (auto const ter = dirLink(view, borrower, loan, sfOwnerNode))
        return ter;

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
