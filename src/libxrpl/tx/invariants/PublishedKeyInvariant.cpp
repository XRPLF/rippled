#include <xrpl/tx/invariants/PublishedKeyInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstdint>

namespace xrpl {

void
ValidPublishedKey::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    switch (after->getType())
    {
        case ltACCOUNT_ROOT: {
            std::int64_t const countBefore = before ? before->at(sfOwnerCount) : 0;
            std::int64_t const countAfter = isDelete ? 0 : after->at(sfOwnerCount);
            ownerCountDelta_ += countAfter - countBefore;
            return;
        }
        case ltTICKET:
            if (isDelete)
                --entryCountDelta_;
            return;
        case ltPUBLISHED_KEY:
            break;
        default:
            return;
    }

    touched_ = true;

    if (isDelete)
    {
        ++deleted_;
        --entryCountDelta_;
        return;
    }

    auto const setFault = [this](char const* fault) {
        if (fault_ == nullptr)
            fault_ = fault;
    };

    if (!before)
    {
        ++created_;
        ++entryCountDelta_;
        createdEntry_ = after;

        // The one place that hashes a key: an entry that exists keeps its key.
        auto const type = uov::parameterSetFromByte(after->at(sfPublicKeyType));
        if (!type)
        {
            setFault("has an unknown key type");
            return;
        }
        auto const data = after->at(sfPublicKeyData);
        if (data.size() != uov::publicKeyBytes(*type))
        {
            setFault("has key data of the wrong size");
            return;
        }
        if (after->key() != keylet::publishedKey(uov::calcKeyID(*type, data)).key)
            setFault("is not at the keylet of its key id");
        return;
    }

    if (before->at(sfPublicKeyType) != after->at(sfPublicKeyType) ||
        before->at(sfPublicKeyData) != after->at(sfPublicKeyData) ||
        before->at(sfOwner) != after->at(sfOwner) ||
        before->at(sfOwnerNode) != after->at(sfOwnerNode))
        setFault("changed a field that never changes");
}

bool
ValidPublishedKey::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (!touched_)
        return true;

    auto const fail = [&j](char const* why) {
        JLOG(j.fatal()) << "Invariant failed: PublishedKey " << why;
        return false;
    };

    if (!view.rules().enabled(featureQuantumUOV))
        return fail("changed while QuantumUOV is disabled");

    if (fault_ != nullptr)
        return fail(fault_);

    auto const txType = tx.getTxnType();
    bool const applied = isTesSuccess(result);
    bool const mayCreate = applied && txType == ttPUBLIC_KEY_SET;
    bool const mayDelete = applied && (txType == ttPUBLIC_KEY_SET || txType == ttACCOUNT_DELETE);
    if ((created_ > 0 && !mayCreate) || (deleted_ > 0 && !mayDelete))
        return fail("created or deleted by another transaction type");

    if (createdEntry_)
    {
        AccountID const owner = createdEntry_->at(sfOwner);
        if (!view.exists(keylet::account(owner)))
            return fail("has no Owner account");

        auto const page =
            view.read(keylet::page(keylet::ownerDir(owner), createdEntry_->at(sfOwnerNode)));
        if (!page || !std::ranges::contains(page->getFieldV256(sfIndexes), createdEntry_->key()))
            return fail("is not in its Owner's directory");
    }

    // An AccountDelete deletes the account with its owner count.
    if (txType == ttPUBLIC_KEY_SET && ownerCountDelta_ != entryCountDelta_)
        return fail("changed without its owner count");

    return true;
}

}  // namespace xrpl
