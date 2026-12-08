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
 * @brief Invariant: every KEMPublicKey entry a transaction touches is well formed.
 *
 * A KEMPublicKey entry is created, changed or deleted only while QuantumKEM is enabled. An
 * entry that remains holds an ML-KEM-1024 encapsulation key that passes the import check, is
 * at the keylet of its Account, and that account exists.
 */
class ValidKEMPublicKey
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
