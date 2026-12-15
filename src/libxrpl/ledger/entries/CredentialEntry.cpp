#include <xrpl/ledger/entries/CredentialEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
TER
CredentialEntry<ViewT>::removeFromLedger(EraseMode eraseMode)
    requires Base::kIsWritable
{
    if (!this->exists())
        return tecNO_ENTRY;

    auto const delSLE = [this](AccountID const& account, SField const& node, bool isOwner) -> TER {
        AccountRootEntryW sleAccount(account, this->applyView(), this->journal());
        if (!sleAccount)
        {
            // LCOV_EXCL_START
            JLOG(this->journal().fatal()) << "Internal error: can't retrieve Owner account.";
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        std::uint64_t const page = this->sleRef().getFieldU64(node);
        if (!this->applyView().dirRemove(keylet::ownerDir(account), page, this->key(), false))
        {
            // LCOV_EXCL_START
            JLOG(this->journal().fatal()) << "Unable to delete Credential from owner.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }

        if (isOwner)
        {
            decreaseOwnerCountForObject(
                this->applyView(),
                sleAccount.mutableRawSle(),
                this->mutableRawSle(),
                1,
                this->journal());
        }

        return tesSUCCESS;
    };

    auto const issuer = this->sleRef().getAccountID(sfIssuer);
    auto const subject = this->sleRef().getAccountID(sfSubject);
    bool const accepted = this->sleRef().isFlag(lsfAccepted);

    auto err = delSLE(issuer, sfIssuerNode, !accepted || (subject == issuer));
    if (!isTesSuccess(err))
        return err;

    if (subject != issuer)
    {
        err = delSLE(subject, sfSubjectNode, accepted);
        if (!isTesSuccess(err))
            return err;
    }

    // Remove object from ledger
    if (eraseMode == EraseMode::Persistent)
    {
        this->applyView().erasePersistent(this->mutableRawSle());
    }
    else
    {
        this->eraseFromView();
    }

    return tesSUCCESS;
}

template class CredentialEntry<ReadView>;
template class CredentialEntry<ApplyView>;

}  // namespace xrpl
