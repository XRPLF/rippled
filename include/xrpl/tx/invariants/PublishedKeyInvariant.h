#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>

namespace xrpl {

/**
 * @brief Invariant: a transaction changes PublishedKey entries only as the
 * rules of the entry allow.
 *
 * - An entry is created, changed or deleted only while QuantumUOV is enabled.
 * - Only a PublicKeySet that succeeds creates an entry. Only a PublicKeySet or an
 *   AccountDelete that succeeds deletes one.
 * - A created entry has a known key type, key data of exactly that type's
 *   size and the keylet of the key id of its key form. Its Owner account
 *   exists and the owner directory of that account holds the entry.
 * - The key type, the key data, the Owner and the owner directory page of an
 *   entry never change.
 * - A PublicKeySet changes the owner counts by one for each entry it creates,
 *   and by minus one for each entry it deletes and each Ticket it consumes.
 */
class ValidPublishedKey
{
private:
    bool touched_ = false;
    std::uint32_t created_ = 0;
    std::uint32_t deleted_ = 0;
    // The first fault that visitEntry found.
    char const* fault_ = nullptr;
    // What the entries ask of the owner counts: 1 for each created entry,
    // minus 1 for each deleted entry and each consumed Ticket.
    std::int64_t entryCountDelta_ = 0;
    // The sum of the changes of the owner count of every account.
    std::int64_t ownerCountDelta_ = 0;
    // A created entry, for the checks that read the view.
    SLE::const_pointer createdEntry_;

public:
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    [[nodiscard]] bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const,
        ReadView const& view,
        beast::Journal const& j) const;
};

}  // namespace xrpl
