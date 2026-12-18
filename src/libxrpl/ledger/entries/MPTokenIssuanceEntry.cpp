#include <xrpl/ledger/entries/MPTokenIssuanceEntry.h>

#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
std::int64_t
MPTokenIssuanceEntry<ViewT>::maxAmount() const
{
    return maxMPTAmount(this->sleRef());
}

template <typename ViewT>
Rate
MPTokenIssuanceEntry<ViewT>::transferRate() const
{
    // The fee is 0-50,000 tenths of a basis point (0-50%) and the rate is
    // 1,000,000,000-1,500,000,000. The rate is 1,000,000,000 + 10,000 * fee.
    // For example, a 50% fee is 50,000 tenths of a basis point, so the rate is
    // 1,000,000,000 + 500,000,000 = 1,500,000,000.
    if (this->sleRef().isFieldPresent(sfTransferFee))
    {
        auto const fee = this->sleRef().at(sfTransferFee);
        XRPL_ASSERT(
            fee <= kMaxTransferFee, "xrpl::MPTokenIssuanceEntry::transferRate : fee is too large");
        return Rate{1'000'000'000u + (10'000 * fee)};
    }

    return kParityRate;
}

template <typename ViewT>
STAmount
MPTokenIssuanceEntry<ViewT>::issuerFundsToSelfIssue() const
{
    MPTIssue const issue{this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer)};
    auto const available = availableAmount();
    return this->readView().balanceHookSelfIssueMPT(issue, available);
}

template <typename ViewT>
void
MPTokenIssuanceEntry<ViewT>::issuerSelfDebitHook(std::uint64_t amount)
    requires Base::kIsWritable
{
    MPTIssue const issue{this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer)};
    auto const available = availableAmount();
    this->applyView().issuerSelfDebitHookMPT(issue, amount, available);
}

template <typename ViewT>
bool
MPTokenIssuanceEntry<ViewT>::isFrozen(AccountID const& account, std::uint8_t depth) const
{
    MPTIssue const mptIssue{this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer)};
    return isGlobalFrozen() || isIndividualFrozen(this->readView(), account, mptIssue) ||
        isVaultPseudoAccountFrozen(account, depth);
}

template <typename ViewT>
bool
MPTokenIssuanceEntry<ViewT>::isVaultPseudoAccountFrozen(
    AccountID const& account,
    std::uint8_t depth) const
{
    auto const& view = this->readView();

    if (!view.rules().enabled(featureSingleAssetVault))
        return false;

    if (depth >= kMaxAssetCheckDepth)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::MPTokenIssuanceEntry::isVaultPseudoAccountFrozen : reached asset check depth");
        return true;
        // LCOV_EXCL_STOP
    }

    if (!this->exists())
        return false;  // A zero MPToken won't block deletion of the MPTokenIssuance.

    auto const issuer = this->sleRef().at(sfIssuer);

    // Post-fixCleanup3_2_0: vault shares carry sfReferenceHolding pointing
    // to the vault pseudo's MPToken or RippleState for the underlying.
    // Read it to derive the underlying asset and recurse, skipping the
    // issuer-account-then-vault chain. Pre-amendment shares (no field)
    // fall back to the chain lookup below.
    if (this->sleRef().isFieldPresent(sfReferenceHolding))
    {
        auto const sleHolding = view.read(keylet::unchecked(this->sleRef().at(sfReferenceHolding)));
        if (!sleHolding)
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::MPTokenIssuanceEntry::isVaultPseudoAccountFrozen : dangling "
                "sfReferenceHolding");
            return false;
            // LCOV_EXCL_STOP
        }
        return isAnyFrozen(view, {issuer, account}, assetOfHolding(*this, *sleHolding), depth + 1);
    }

    AccountRootEntryR const mptIssuer(issuer, view);
    if (!mptIssuer)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::MPTokenIssuanceEntry::isVaultPseudoAccountFrozen : null MPToken issuer");
        return false;
        // LCOV_EXCL_STOP
    }

    if (!mptIssuer->isFieldPresent(sfVaultID))
        return false;  // This is not a Vault pseudo-account, the common case.

    auto const vault = view.read(keylet::vault(mptIssuer->at(sfVaultID)));
    if (vault == nullptr)
    {  // LCOV_EXCL_START
        UNREACHABLE("xrpl::MPTokenIssuanceEntry::isVaultPseudoAccountFrozen : null vault");
        return false;
        // LCOV_EXCL_STOP
    }

    return isAnyFrozen(view, {issuer, account}, vault->at(sfAsset), depth + 1);
}

template <typename ViewT>
bool
MPTokenIssuanceEntry<ViewT>::isSoleShareholder(AccountID const& account) const
{
    std::uint64_t const outstanding = this->sleRef().at(sfOutstandingAmount);
    if (outstanding == 0)
        return false;

    auto const shareMPTID = makeMptID(this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer));
    auto const sleToken = this->readView().read(keylet::mptoken(shareMPTID, account));
    if (!sleToken)
        return false;  // LCOV_EXCL_LINE

    return sleToken->at(sfMPTAmount) == outstanding;
}

template <typename ViewT>
TER
MPTokenIssuanceEntry<ViewT>::canTransfer(
    AccountID const& from,
    AccountID const& to,
    WaiveMPTCanTransfer waive,
    std::uint8_t depth) const
{
    if (!this->exists())
        return tecOBJECT_NOT_FOUND;

    auto const& view = this->readView();

    auto const issuer = this->sleRef().at(sfIssuer);
    if (waive == WaiveMPTCanTransfer::Yes || from == issuer || to == issuer)
        return tesSUCCESS;

    if (!this->sleRef().isFlag(lsfMPTCanTransfer))
        return TER{tecNO_AUTH};

    // Post-fixCleanup3_2_0: vault shares carry sfReferenceHolding pointing
    // to the vault pseudo's MPToken or RippleState for the underlying asset.
    // Third-party transfers inherit the underlying's transferability.
    // Issuer-involving transfers and waived callers returned tesSUCCESS above.
    //
    // The recursive call always passes WaiveMPTCanTransfer::No so that
    // a waived outer caller does not transitively unlock the underlying.
    if (view.rules().enabled(fixCleanup3_2_0) && this->sleRef().isFieldPresent(sfReferenceHolding))
    {
        // Defensive depth bound on the inheritance recursion. Unreachable
        // in practice (vault-of-vault-shares is forbidden at VaultCreate).
        if (depth >= kMaxAssetCheckDepth)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::MPTokenIssuanceEntry::canTransfer : reached asset check depth");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        auto const sleHolding = view.read(keylet::unchecked(this->sleRef().at(sfReferenceHolding)));
        if (!sleHolding)
            return tefINTERNAL;  // LCOV_EXCL_LINE

        return xrpl::canTransfer(
            view, assetOfHolding(*this, *sleHolding), from, to, WaiveMPTCanTransfer::No, depth + 1);
    }

    return tesSUCCESS;
}

template <typename ViewT>
TER
MPTokenIssuanceEntry<ViewT>::canTrade(std::uint8_t depth) const
{
    if (!this->exists())
        return tecOBJECT_NOT_FOUND;
    if (!this->sleRef().isFlag(lsfMPTCanTrade))
        return tecNO_PERMISSION;

    auto const& view = this->readView();

    // Post-fixCleanup3_2_0: vault shares inherit the underlying
    // asset's tradability. A share whose underlying has been
    // removed from trading cannot itself be placed on the DEX.
    if (view.rules().enabled(fixCleanup3_2_0) && this->sleRef().isFieldPresent(sfReferenceHolding))
    {
        // Defensive depth bound on the inheritance recursion.
        // Unreachable in practice (vault-of-vault-shares
        // forbidden at VaultCreate).
        if (depth >= kMaxAssetCheckDepth)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::MPTokenIssuanceEntry::canTrade : reached asset check depth");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }
        auto const sleHolding = view.read(keylet::unchecked(this->sleRef().at(sfReferenceHolding)));
        if (!sleHolding)
            return tefINTERNAL;  // LCOV_EXCL_LINE

        return xrpl::canTrade(view, assetOfHolding(*this, *sleHolding), depth + 1);
    }

    return tesSUCCESS;
}

template class MPTokenIssuanceEntry<ReadView>;
template class MPTokenIssuanceEntry<ApplyView>;

}  // namespace xrpl
