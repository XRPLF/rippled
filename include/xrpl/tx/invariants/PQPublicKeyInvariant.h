#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <vector>

namespace xrpl {

/**
 * @brief Invariant: every PQPublicKey entry a transaction touches is well
 * formed.
 *
 * A PQPublicKey entry is created, changed or deleted only while QuantumUOV
 * is enabled. An entry that remains has a known key type, key
 * data of exactly that type's size, the keylet of the key id of its key
 * form, and an Owner whose account exists.
 */
class ValidPQPublicKey
{
    bool touched_ = false;
    std::vector<SLE::const_pointer> live_;

public:
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

}  // namespace xrpl
