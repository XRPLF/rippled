#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <optional>
#include <vector>

namespace xrpl {

/**
 * @brief Invariant: only SetManifest creates or changes a Manifest ledger
 * entry, and only SetManifest and AccountDelete delete one.
 *
 * SetManifest replaces a validator's Manifest entries with those of a newer
 * manifest and never removes the last one, and the ledger lookup of a
 * validator key trusts its content after a signature check.
 *
 * AccountDelete deletes the Manifest entries of its Account with the account.
 * It deletes no revocation, no entry of another account, and no entry whose
 * partner stays in the ledger. No other transaction type has a reason to
 * touch one.
 */
class ValidManifestEntry
{
    // A Manifest entry that the transaction deleted.
    struct Deleted
    {
        AccountID account;
        UInt256 key;
        // The key of the other copy. Absent for a revocation.
        std::optional<UInt256> partner;
    };

    bool createdOrChanged_ = false;
    bool revocationDeleted_ = false;
    std::vector<Deleted> deleted_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

}  // namespace xrpl
