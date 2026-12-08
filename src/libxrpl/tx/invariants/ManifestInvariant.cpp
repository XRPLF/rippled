#include <xrpl/tx/invariants/ManifestInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstdint>
#include <limits>

namespace xrpl {

void
ValidManifestEntry::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // ApplyStateTable::visit gives each entry an `after` that is not null.
    // The `after` of a deleted entry is the entry that was erased. `before` is
    // null when the ledger that the changes apply to does not hold the entry.
    if (isDelete)
    {
        if (after->getType() != ltMANIFEST)
            return;
        if (after->at(sfSequence) == std::numeric_limits<std::uint32_t>::max())
            revocationDeleted_ = true;
        deleted_.push_back({
            .account = after->at(sfAccount),
            .key = after->key(),
            .partner = after->at(~sfManifestID),
        });
        return;
    }

    if ((before && before->getType() == ltMANIFEST) || after->getType() == ltMANIFEST)
        createdOrChanged_ = true;
}

bool
ValidManifestEntry::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (!view.rules().enabled(featureOnChainManifests))
        return true;

    if ((!createdOrChanged_ && deleted_.empty()) || tx.getTxnType() == ttMANIFEST_SET)
        return true;

    if (tx.getTxnType() == ttACCOUNT_DELETE)
    {
        auto const isDeleted = [&](UInt256 const& key) {
            return std::ranges::any_of(
                deleted_, [&](Deleted const& entry) { return entry.key == key; });
        };
        // AccountDelete deletes the Manifest entries of its own account, and
        // deletes both copies of a manifest together.
        bool const ownPairs = std::ranges::all_of(deleted_, [&](Deleted const& entry) {
            return entry.account == tx[sfAccount] && (!entry.partner || isDeleted(*entry.partner));
        });
        if (!createdOrChanged_ && !revocationDeleted_ && ownPairs)
            return true;

        JLOG(j.fatal()) << "Invariant failed: AccountDelete changed a Manifest entry that it may "
                           "not change";
        return false;
    }

    JLOG(j.fatal()) << "Invariant failed: a Manifest entry was changed by a transaction "
                       "other than SetManifest";
    return false;
}

}  // namespace xrpl
