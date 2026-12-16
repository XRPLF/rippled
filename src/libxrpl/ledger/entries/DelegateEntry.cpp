#include <xrpl/ledger/entries/DelegateEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Permissions.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>

#include <algorithm>
#include <unordered_set>

namespace xrpl {

template <typename ViewT>
NotTEC
DelegateEntry<ViewT>::checkTxPermission(STTx const& tx) const
{
    if (!this->exists())
        return terNO_DELEGATE_PERMISSION;

    auto const& sle = this->sleRef();
    auto const permissionArray = sle.getFieldArray(sfPermissions);
    auto const txPermission = Permission::txToPermissionType(tx.getTxnType());

    bool const allowed = std::ranges::any_of(permissionArray, [&](auto const& permission) {
        return permission.at(sfPermissionValue) == txPermission;
    });

    return allowed ? NotTEC{tesSUCCESS} : NotTEC{terNO_DELEGATE_PERMISSION};
}

template <typename ViewT>
std::unordered_set<GranularPermissionType>
DelegateEntry<ViewT>::getGranularPermission(TxType const& type) const
{
    std::unordered_set<GranularPermissionType> granularPermissions;
    if (!this->exists())
        return granularPermissions;

    auto const& sle = this->sleRef();
    auto const permissionArray = sle.getFieldArray(sfPermissions);
    for (auto const& permission : permissionArray)
    {
        auto const permissionValue = permission.at(sfPermissionValue);
        auto const granularValue = static_cast<GranularPermissionType>(permissionValue);
        auto const& permType = Permission::getInstance().getGranularTxType(granularValue);
        if (permType && *permType == type)
            granularPermissions.insert(granularValue);
    }

    return granularPermissions;
}

template <typename ViewT>
TER
DelegateEntry<ViewT>::removeFromLedger()
    requires Base::kIsWritable
{
    if (!this->exists())
    {
        // Callers resolve the entry from an existing ledger object.
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::DelegateEntry::removeFromLedger : missing entry");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto& sle = this->sleRef();
    auto const delegator = sle.at(sfAccount);
    auto const delegatee = sle.at(sfAuthorize);

    // Remove from the delegating account's owner directory.
    if (!this->applyView().dirRemove(
            keylet::ownerDir(delegator), sle.at(sfOwnerNode), this->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(this->journal().fatal())
            << "DelegateEntry::removeFromLedger: unable to delete Delegate from owner.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    // Remove from the authorized account's owner directory, if present.
    if (auto const optPage = sle.at(~sfDestinationNode))
    {
        if (!this->applyView().dirRemove(keylet::ownerDir(delegatee), *optPage, this->key(), false))
        {
            // LCOV_EXCL_START
            JLOG(this->journal().fatal())
                << "DelegateEntry::removeFromLedger: unable to delete Delegate from authorized "
                   "account.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    // Only the delegating account's owner count was incremented on creation.
    AccountRootEntryW sleOwner(delegator, this->applyView(), this->journal());
    if (!sleOwner)
    {
        // The delegating account owns the entry, so its root exists.
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::DelegateEntry::removeFromLedger : missing owner");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    decreaseOwnerCountForObject(
        this->applyView(), sleOwner.mutableRawSle(), this->mutableRawSle(), 1, this->journal());

    this->eraseFromView();

    return tesSUCCESS;
}

template class DelegateEntry<ReadView>;
template class DelegateEntry<ApplyView>;

}  // namespace xrpl
