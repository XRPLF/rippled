#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

namespace xrpl {

/**
 * @brief Invariant: only SetManifest creates, changes or deletes a Manifest
 * ledger entry.
 *
 * SetManifest replaces a validator's Manifest entries with those of a newer
 * manifest and never removes the last one, and the ledger lookup of a
 * validator key trusts its content after a signature check. No other
 * transaction type has a reason to touch one.
 */
class ValidManifestEntry
{
    bool touched_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

}  // namespace xrpl
