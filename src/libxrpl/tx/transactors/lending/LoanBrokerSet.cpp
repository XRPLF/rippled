#include <xrpl/tx/transactors/lending/LoanBrokerSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STCurrency.h>
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

// True when the transaction carries any of the broker's collateral terms other than its Oracles
// and their maximum age.
bool
hasFixedCollateralTerms(STTx const& tx)
{
    static std::array<SField const*, 6> const kFixedTermFields{
        &sfCollateralAsset,
        &sfLTVInitial,
        &sfLTVMaintenance,
        &sfLTVLiquidation,
        &sfMarginCallPeriod,
        &sfLiquidationBonus,
    };
    return std::ranges::any_of(
        kFixedTermFields, [&tx](SField const* field) { return tx.isFieldPresent(*field); });
}

// True when the transaction carries any of the broker's collateral terms.
bool
hasCollateralTerms(STTx const& tx)
{
    return hasFixedCollateralTerms(tx) || tx.isFieldPresent(sfPriceOracles) ||
        tx.isFieldPresent(sfPriceMaxAge);
}

/* sfPriceOracles and sfPriceMaxAge come together, with an age above 0, which only a quote dated
 * ahead of the ledger could meet, and each listed Oracle is a distinct sfPriceOracle, at most
 * kMaxPriceOracles of them.
 */
NotTEC
checkPriceOracles(STTx const& tx)
{
    using namespace lending;

    bool const hasOracles = tx.isFieldPresent(sfPriceOracles);
    if (hasOracles != tx.isFieldPresent(sfPriceMaxAge))
        return temMALFORMED;
    if (!hasOracles)
        return tesSUCCESS;
    if (tx[sfPriceMaxAge] == 0)
        return temMALFORMED;

    auto const& oracles = tx.getFieldArray(sfPriceOracles);
    if (oracles.empty() || oracles.size() > kMaxPriceOracles)
        return temMALFORMED;
    std::set<std::pair<AccountID, std::uint32_t>> listed;
    // The sfPriceOracle template requires sfOwner and sfOracleDocumentID.
    for (auto const& oracle : oracles)
    {
        if (oracle.getFName() != sfPriceOracle ||
            !listed.emplace(oracle[sfOwner], oracle[sfOracleDocumentID]).second)
            return temMALFORMED;
    }
    return tesSUCCESS;
}

/* Checks the collateral terms of a new LoanBroker that need no ledger state.
 * Terms without sfCollateralAsset are malformed. With it, the loan-to-value
 * levels must satisfy 0 < initial < maintenance < liquidation and
 * liquidation × (1 + bonus) < 1, so a liquidation at any level up to
 * liquidation lowers the loan-to-value, and the bonus is at most
 * kMaxLiquidationBonus. The Oracles pass checkPriceOracles; they name
 * currencies only, so they cannot price an MPT.
 */
NotTEC
checkCollateralTerms(STTx const& tx)
{
    using namespace lending;

    auto const collateralAsset = tx[~sfCollateralAsset];
    if (!collateralAsset)
        return hasCollateralTerms(tx) ? NotTEC{temMALFORMED} : NotTEC{tesSUCCESS};

    std::uint64_t const unity = kTenthBipsPerUnity.value();
    std::uint64_t const initial = tx[~sfLTVInitial].value_or(0);
    std::uint64_t const maintenance = tx[~sfLTVMaintenance].value_or(0);
    std::uint64_t const liquidation = tx[~sfLTVLiquidation].value_or(0);
    std::uint64_t const bonus = tx[~sfLiquidationBonus].value_or(0);
    if (bonus > kMaxLiquidationBonus.value())
        return temMALFORMED;
    if (initial == 0 || initial >= maintenance || maintenance >= liquidation ||
        liquidation * (unity + bonus) >= unity * unity)
        return temMALFORMED;

    if (auto const ret = checkPriceOracles(tx))
        return ret;
    if (tx.isFieldPresent(sfPriceOracles) && collateralAsset->holds<MPTIssue>())
        return temMALFORMED;
    return tesSUCCESS;
}

/* Returns tecNO_PERMISSION when the issuer of asset can claw it back: an IOU
 * issuer with lsfAllowTrustLineClawback or an MPT issuance with
 * lsfMPTCanClawback. The issuer or issuance exists, as canAddHolding or the
 * Vault holding the asset has established.
 */
TER
checkCollateralClawback(ReadView const& view, Asset const& asset)
{
    if (asset.holds<MPTIssue>())
    {
        auto const sle = view.read(keylet::mptokenIssuance(asset.get<MPTIssue>().getMptID()));
        if (!sle)                // LCOV_EXCL_LINE
            return tecINTERNAL;  // LCOV_EXCL_LINE
        return sle->isFlag(lsfMPTCanClawback) ? TER{tecNO_PERMISSION} : TER{tesSUCCESS};
    }
    auto const& issue = asset.get<Issue>();
    if (isXRP(issue))
        return tesSUCCESS;
    auto const sle = view.read(keylet::account(issue.account));
    if (!sle)                // LCOV_EXCL_LINE
        return tecINTERNAL;  // LCOV_EXCL_LINE
    return sle->isFlag(lsfAllowTrustLineClawback) ? TER{tecNO_PERMISSION} : TER{tesSUCCESS};
}

/* Each Oracle tx lists must exist and carry a PriceData for the collateral's currency in the
 * vault asset's.
 */
TER
checkListedOracles(
    ReadView const& view,
    STTx const& tx,
    Asset const& collateralAsset,
    Asset const& vaultAsset,
    beast::Journal j)
{
    Currency const& baseAsset = collateralAsset.get<Issue>().currency;
    Currency const& quoteAsset = vaultAsset.get<Issue>().currency;
    for (auto const& listed : tx.getFieldArray(sfPriceOracles))
    {
        auto const oracle = view.read(keylet::oracle(listed[sfOwner], listed[sfOracleDocumentID]));
        if (!oracle)
        {
            JLOG(j.warn()) << "Listed Oracle does not exist.";
            return tecNO_ENTRY;
        }
        auto const& series = oracle->getFieldArray(sfPriceDataSeries);
        if (std::ranges::none_of(series, [&](STObject const& data) {
                return data.getFieldCurrency(sfBaseAsset).currency() == baseAsset &&
                    data.getFieldCurrency(sfQuoteAsset).currency() == quoteAsset;
            }))
        {
            JLOG(j.warn()) << "Listed Oracle does not price the collateral in the vault asset.";
            return tecNO_ENTRY;
        }
    }
    return tesSUCCESS;
}

/* Checks the collateral terms of a new LoanBroker against its Vault's asset
 * and the listed Oracles. Collateral in the vault asset takes no oracles and
 * no bonus. Other collateral needs oracles, a vault asset an oracle can name
 * (XRP or IOU), and a holding the broker pseudo-account can open. Collateral
 * its issuer can claw back is refused. The listed Oracles pass
 * checkListedOracles.
 */
TER
checkCollateralSources(
    ReadView const& view,
    STTx const& tx,
    Asset const& vaultAsset,
    beast::Journal j)
{
    auto const collateralAsset = tx[~sfCollateralAsset];
    if (!collateralAsset)
        return tesSUCCESS;

    bool const hasOracles = tx.isFieldPresent(sfPriceOracles);
    if (*collateralAsset == vaultAsset)
    {
        if (hasOracles || tx[~sfLiquidationBonus].value_or(0) != 0)
        {
            JLOG(j.warn()) << "Collateral in the vault asset takes no oracles and no bonus.";
            return tecNO_PERMISSION;
        }
    }
    else
    {
        if (!hasOracles || !vaultAsset.holds<Issue>())
        {
            JLOG(j.warn()) << "Collateral in another asset needs oracles and an XRP or IOU vault.";
            return tecNO_PERMISSION;
        }
        if (auto const ter = canAddHolding(view, *collateralAsset))
            return ter;
    }

    if (auto const ter = checkCollateralClawback(view, *collateralAsset))
    {
        JLOG(j.warn()) << "Collateral asset can be clawed back.";
        return ter;
    }

    if (!hasOracles)
        return tesSUCCESS;
    return checkListedOracles(view, tx, *collateralAsset, vaultAsset, j);
}

/* An existing LoanBroker's Oracles may be replaced only once none of them exists on the ledger,
 * when no price can come from them again; the new ones pass checkListedOracles.
 */
TER
checkOracleReplacement(
    ReadView const& view,
    STTx const& tx,
    SLE const& broker,
    Asset const& vaultAsset,
    beast::Journal j)
{
    if (!broker.isFieldPresent(sfPriceOracles))
    {
        JLOG(j.warn()) << "LoanBroker does not price collateral by Oracle.";
        return tecNO_PERMISSION;
    }
    for (auto const& listed : broker.getFieldArray(sfPriceOracles))
    {
        if (view.exists(keylet::oracle(listed[sfOwner], listed[sfOracleDocumentID])))
        {
            JLOG(j.warn()) << "A listed Oracle of the LoanBroker still exists.";
            return tecNO_PERMISSION;
        }
    }
    return checkListedOracles(view, tx, broker[sfCollateralAsset], vaultAsset, j);
}

}  // namespace

bool
LoanBrokerSet::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!ctx.rules.enabled(featureLendingProtocolV1_2) && ctx.tx.isFieldPresent(sfDomainID))
        return false;
    if (!ctx.rules.enabled(featureLoanCollateral) && hasCollateralTerms(ctx.tx))
        return false;
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

NotTEC
LoanBrokerSet::preflight(PreflightContext const& ctx)
{
    using namespace lending;

    auto const& tx = ctx.tx;
    if (auto const data = tx[~sfData];
        data && !data->empty() && !validDataLength(tx[~sfData], kMaxDataPayloadLength))
        return temINVALID;
    if (!validNumericRange(tx[~sfManagementFeeRate], kMaxManagementFeeRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfCoverRateMinimum], kMaxCoverRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfCoverRateLiquidation], kMaxCoverRate))
        return temINVALID;
    if (!validNumericRange(tx[~sfDebtMaximum], Number(kMaxMpTokenAmount), Number(0)))
        return temINVALID;

    if (tx.isFieldPresent(sfLoanBrokerID))
    {
        // We're modifying an existing LoanBroker.
        // Fixed fields can not be specified if we're modifying an existing
        // LoanBroker Object
        if (tx.isFieldPresent(sfManagementFeeRate) || tx.isFieldPresent(sfCoverRateMinimum) ||
            tx.isFieldPresent(sfCoverRateLiquidation))
            return temINVALID;

        if (tx[sfLoanBrokerID] == beast::kZero)
            return temINVALID;

        // Cannot change private flag on existing broker
        if (tx.isFlag(tfLoanBrokerPrivate))
        {
            return temINVALID;
        }

        // Collateral terms are fixed at creation, except that the Oracles and their maximum age
        // replace dead Oracles together.
        if (hasFixedCollateralTerms(tx) ||
            tx.isFieldPresent(sfPriceOracles) != tx.isFieldPresent(sfPriceMaxAge))
            return temINVALID;
        if (auto const ret = checkPriceOracles(tx))
            return ret;
    }
    else
    {
        // We're creating a new LoanBroker.
        if (auto const domainID = tx[~sfDomainID])
        {
            if (*domainID == beast::kZero)
            {
                // DomainID must not be zero if provided
                return temMALFORMED;
            }
            if (!tx.isFlag(tfLoanBrokerPrivate))
            {
                // Public brokers cannot have a DomainID
                return temINVALID;
            }
        }

        if (auto const ret = checkCollateralTerms(tx))
            return ret;
    }

    if (tx[sfVaultID] == beast::kZero)
        return temINVALID;

    {
        auto const minimumZero = tx[~sfCoverRateMinimum].value_or(0) == 0;
        auto const liquidationZero = tx[~sfCoverRateLiquidation].value_or(0) == 0;
        // Both must be zero or non-zero.
        if (minimumZero != liquidationZero)
        {
            return temINVALID;
        }
    }

    return tesSUCCESS;
}

std::vector<OptionaledField<STNumber>> const&
LoanBrokerSet::getValueFields()
{
    static std::vector<OptionaledField<STNumber>> const kValueFields{~sfDebtMaximum};

    return kValueFields;
}

std::uint32_t
LoanBrokerSet::getFlagsMask(PreflightContext const& ctx)
{
    if (ctx.rules.enabled(featureLendingProtocolV1_2))
    {
        return tfLoanBrokerSetMask;
    }
    return tfUniversalMask;
}

TER
LoanBrokerSet::preclaim(PreclaimContext const& ctx)
{
    auto const& tx = ctx.tx;

    auto const account = tx[sfAccount];
    auto const vaultID = tx[sfVaultID];

    auto const sleVault = ctx.view.read(keylet::vault(vaultID));
    if (!sleVault)
    {
        JLOG(ctx.j.warn()) << "Vault does not exist.";
        return tecNO_ENTRY;
    }
    Asset const asset = sleVault->at(sfAsset);

    if (account != sleVault->at(sfOwner))
    {
        JLOG(ctx.j.warn()) << "Account is not the owner of the Vault.";
        return tecNO_PERMISSION;
    }

    // A broker's owner is the vault owner, who must not also be, or be about
    // to become, the vault's manager.
    if (ctx.view.rules().enabled(featureManagedVault))
    {
        if (auto const manager = ctx.view.read(keylet::vaultManager(vaultID)))
        {
            bool const pendingManager = manager->isFieldPresent(sfPendingUpdate) &&
                manager->getFieldObject(sfPendingUpdate)[~sfManager] == account;
            if (manager->at(sfManager) == account || pendingManager)
            {
                JLOG(ctx.j.warn()) << "Vault owner is the vault's manager.";
                return tecROLE_CONFLICT;
            }
        }
    }

    if (auto const brokerID = tx[~sfLoanBrokerID])
    {
        // Updating an existing Broker

        auto const sleBroker = ctx.view.read(keylet::loanBroker(*brokerID));
        if (!sleBroker)
        {
            JLOG(ctx.j.warn()) << "LoanBroker does not exist.";
            return tecNO_ENTRY;
        }
        if (vaultID != sleBroker->at(sfVaultID))
        {
            JLOG(ctx.j.warn()) << "Can not change VaultID on an existing LoanBroker.";
            return tecNO_PERMISSION;
        }
        // The Account owns the Vault, the LoanBroker is on it, and only the Vault owner creates
        // LoanBrokers on a Vault.
        // LCOV_EXCL_START
        if (account != sleBroker->at(sfOwner))
        {
            JLOG(ctx.j.warn()) << "Account is not the owner of the LoanBroker.";
            return tecNO_PERMISSION;
        }
        // LCOV_EXCL_STOP

        if (auto const debtMax = tx[~sfDebtMaximum])
        {
            // Can't reduce the debt maximum below the current total debt
            auto const currentDebtTotal = sleBroker->at(sfDebtTotal);
            if (*debtMax != 0 && *debtMax < currentDebtTotal)
            {
                JLOG(ctx.j.warn()) << "Cannot reduce DebtMaximum below current DebtTotal.";
                return tecLIMIT_EXCEEDED;
            }
        }

        if (!sleBroker->isFlag(lsfLoanBrokerPrivate) && tx.isFieldPresent(sfDomainID))
            return tecNO_PERMISSION;

        if (tx.isFieldPresent(sfPriceOracles))
        {
            if (auto const ter = checkOracleReplacement(ctx.view, tx, *sleBroker, asset, ctx.j))
                return ter;
        }
    }
    else
    {
        // LP V1.1: only closed-ended vaults may host a loan broker. The
        // lending protocol relies on the closed-ended Subscription /
        // Investment / Redemption phase structure; attaching a broker to
        // an open-ended vault has no well-defined lifecycle. VaultCreate
        // stays unrestricted so existing open-ended flows keep working;
        // the constraint is enforced here, at the point where the vault
        // is first bound to the lending protocol.
        // LP V1.2 lifts this for accrual vaults: a continuous price has no step
        // to front-run, so an open-ended or rolling vault is safe to deal on
        // while interest is being earned. Cash basis keeps the restriction,
        // because its price still moves in a step at each payment.
        bool const accrualPriced = ctx.view.rules().enabled(featureVaultContinuousAccrual) &&
            getAccountingMethod(sleVault) == kVaultAccountingAccrual;

        if (ctx.view.rules().enabled(featureLendingProtocolV1_1) && !accrualPriced &&
            getVaultKind(sleVault) != VaultKind::ClosedEnded)
        {
            JLOG(ctx.j.warn()) << "LoanBroker requires a closed-ended Vault.";
            return tecNO_PERMISSION;
        }

        if (auto const ter = canAddHolding(ctx.view, asset))
            return ter;

        if (auto const ter = checkFrozen(ctx.view, sleVault->at(sfAccount), sleVault->at(sfAsset)))
        {
            JLOG(ctx.j.warn()) << "Vault pseudo-account is frozen.";
            return ter;
        }

        if (auto const ter = checkCollateralSources(ctx.view, tx, asset, ctx.j))
            return ter;
    }

    if (auto const domainID = tx[~sfDomainID]; domainID && *domainID != beast::kZero)
    {
        if (!ctx.view.exists(keylet::permissionedDomain(*domainID)))
        {
            JLOG(ctx.j.warn()) << "Domain does not exist.";
            return tecOBJECT_NOT_FOUND;
        }
    }

    // Check that relevant values can be represented as the vault asset
    // type. This is mostly only relevant for integral (non-IOU) types.
    // fixCleanup3_5_0 also rejects out-of-range values, e.g. XRP above
    // STAmount::kMaxNativeN, which would otherwise throw.
    bool const fix350Enabled = ctx.view.rules().enabled(fixCleanup3_5_0);
    // Whether value converts to an amount of asset unchanged.
    auto const exact = [&asset](Number const& value) { return STAmount{asset, value} == value; };
    for (auto const& field : getValueFields())
    {
        if (auto const value = tx[field]; value &&
            ((fix350Enabled && !isRepresentable(asset, *value)) || !exact(*value) ||
             (getVaultVersion(sleVault) == VaultVersion::FixedPrecision &&
              !isOnVaultBaseGrid(asset, *value, getVaultBaseScale(sleVault)))))
        {
            JLOG(ctx.j.warn()) << field.f->getName() << " (" << *value
                               << ") can not be represented as a(n) " << to_string(asset) << ".";
            return tecPRECISION_LOSS;
        }
    }

    return tesSUCCESS;
}

TER
LoanBrokerSet::doApply()
{
    auto const& tx = ctx_.tx;
    auto& view = ctx_.view();

    if (auto const brokerID = tx[~sfLoanBrokerID])
    {
        // Modify an existing LoanBroker
        auto const broker = view.peek(keylet::loanBroker(*brokerID));
        if (!broker)  // LCOV_EXCL_LINE
        {
            // This should be impossible
            // LCOV_EXCL_START
            JLOG(j_.fatal()) << "LoanBroker does not exist.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }

        auto const vault = view.read(keylet::vault(broker->at(sfVaultID)));
        if (!vault)              // LCOV_EXCL_LINE
            return tecINTERNAL;  // LCOV_EXCL_LINE

        auto const vaultAsset = vault->at(sfAsset);

        if (auto const data = tx[~sfData])
            broker->at(sfData) = *data;
        if (auto const debtMax = tx[~sfDebtMaximum])
            broker->at(sfDebtMaximum) = *debtMax;
        if (tx.isFieldPresent(sfPriceOracles))
        {
            broker->setFieldArray(sfPriceOracles, tx.getFieldArray(sfPriceOracles));
            broker->at(sfPriceMaxAge) = tx[sfPriceMaxAge];
        }

        if (auto const domainID = tx[~sfDomainID])
        {
            if (*domainID != beast::kZero)
            {
                broker->setFieldH256(sfDomainID, *domainID);
            }
            else if (broker->isFieldPresent(sfDomainID))
            {
                broker->makeFieldAbsent(sfDomainID);
            }
        }

        view.update(broker);

        associateAsset(*broker, vaultAsset);
    }
    else
    {
        // Create a new LoanBroker pointing back to the given Vault
        auto const vaultID = tx[sfVaultID];
        auto const sleVault = view.read(keylet::vault(vaultID));
        if (!sleVault)  // LCOV_EXCL_LINE
        {
            // This should be impossible
            // LCOV_EXCL_START
            JLOG(j_.fatal()) << "Vault does not exist.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
        auto const vaultPseudoID = sleVault->at(sfAccount);
        auto const vaultAsset = sleVault->at(sfAsset);
        auto const sequence = tx.getSeqProxy();

        auto const owner = view.peek(keylet::account(accountID_));
        if (!owner)  // LCOV_EXCL_LINE
        {
            // This should be impossible
            // LCOV_EXCL_START
            JLOG(j_.fatal()) << "Account does not exist.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
        auto const broker = std::make_shared<SLE>(keylet::loanBroker(accountID_, sequence));

        // dirLink fails only on a directory at its maximum page count.
        // LCOV_EXCL_START
        if (auto const ter = dirLink(view, accountID_, broker))
            return ter;
        if (auto const ter = dirLink(view, vaultPseudoID, broker, sfVaultNode))
            return ter;
        // LCOV_EXCL_STOP

        // Increases the owner count by two: one for the LoanBroker object, and
        // one for the pseudo-account.
        increaseOwnerCount(view, owner, {}, 2, j_);
        if (preFeeBalance_ < accountReserve(view, owner, j_))
            return tecINSUFFICIENT_RESERVE;

        auto maybePseudo = createPseudoAccount(view, broker->key(), sfLoanBrokerID);
        if (!maybePseudo)                // LCOV_EXCL_LINE
            return maybePseudo.error();  // LCOV_EXCL_LINE
        auto const& pseudo = *maybePseudo;
        AccountID const pseudoId = pseudo->at(sfAccount);

        // Preclaim's canAddHolding and checkFrozen of the Vault asset, and the owner's reserve
        // checked above, leave the new pseudo-account's holding no failure.
        // LCOV_EXCL_START
        if (auto ter = addEmptyHolding(
                ctx_.getApplyViewContext(), pseudoId, preFeeBalance_, sleVault->at(sfAsset), j_))
            return ter;
        // LCOV_EXCL_STOP

        // The pseudo-account holds collateral in another asset on its own holding.
        auto const collateralAsset = tx[~sfCollateralAsset];
        if (collateralAsset && *collateralAsset != vaultAsset)
        {
            if (auto ter = addEmptyHolding(
                    ctx_.getApplyViewContext(), pseudoId, preFeeBalance_, *collateralAsset, j_))
                return ter;
        }

        // Initialize data fields:
        broker->at(sfSequence) = sequence.value();
        broker->at(sfVaultID) = vaultID;
        broker->at(sfOwner) = accountID_;
        broker->at(sfAccount) = pseudoId;
        // The LoanSequence indexes loans created by this broker, starting at 1
        broker->at(sfLoanSequence) = 1;
        if (auto const data = tx[~sfData])
            broker->at(sfData) = *data;
        if (auto const rate = tx[~sfManagementFeeRate])
            broker->at(sfManagementFeeRate) = *rate;
        if (auto const debtMax = tx[~sfDebtMaximum])
            broker->at(sfDebtMaximum) = *debtMax;
        if (auto const coverMin = tx[~sfCoverRateMinimum])
            broker->at(sfCoverRateMinimum) = *coverMin;
        if (auto const coverLiq = tx[~sfCoverRateLiquidation])
            broker->at(sfCoverRateLiquidation) = *coverLiq;
        if (collateralAsset)
        {
            broker->setFieldIssue(sfCollateralAsset, STIssue{sfCollateralAsset, *collateralAsset});
            if (tx.isFieldPresent(sfPriceOracles))
                broker->setFieldArray(sfPriceOracles, tx.getFieldArray(sfPriceOracles));
            // A term of 0 is left absent; readers take an absent term as 0.
            for (auto const* field : {
                     &sfPriceMaxAge,
                     &sfLTVInitial,
                     &sfLTVMaintenance,
                     &sfLTVLiquidation,
                     &sfMarginCallPeriod,
                     &sfLiquidationBonus,
                 })
            {
                if (auto const value = tx[~*field]; value && *value != 0)
                    broker->at(*field) = *value;
            }
        }

        if (tx.isFlag(tfLoanBrokerPrivate))
        {
            broker->setFlag(lsfLoanBrokerPrivate);
            if (auto const domainID = tx[~sfDomainID])
                broker->setFieldH256(sfDomainID, *domainID);
        }

        view.insert(broker);

        associateAsset(*broker, vaultAsset);
    }

    return tesSUCCESS;
}

void
LoanBrokerSet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanBrokerSet::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
