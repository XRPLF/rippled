#include <xrpl/tx/invariants/ManifestInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

namespace xrpl {

void
ValidManifestEntry::visitEntry(bool, SLE::ConstRef before, SLE::ConstRef after)
{
    if ((before && before->getType() == ltMANIFEST) || (after && after->getType() == ltMANIFEST))
        touched_ = true;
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

    if (!touched_ || tx.getTxnType() == ttMANIFEST_SET)
        return true;

    JLOG(j.fatal()) << "Invariant failed: a Manifest entry was changed by a transaction "
                       "other than SetManifest";
    return false;
}

}  // namespace xrpl
