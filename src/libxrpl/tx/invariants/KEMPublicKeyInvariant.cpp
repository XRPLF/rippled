#include <xrpl/tx/invariants/KEMPublicKeyInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

namespace xrpl {

void
ValidKEMPublicKey::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const& sle = after ? after : before;
    if (!sle || sle->getType() != ltKEM_PUBLIC_KEY)
        return;

    touched_ = true;
    if (!isDelete)
        live_.push_back(after);
}

bool
ValidKEMPublicKey::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (!touched_)
        return true;

    auto const fail = [&j](char const* why) {
        JLOG(j.fatal()) << "Invariant failed: KEMPublicKey " << why;
        return false;
    };

    if (!view.rules().enabled(featureQuantumKEM))
        return fail("changed while QuantumKEM is disabled");

    for (auto const& sle : live_)
    {
        if (!mlkemKeyValid(MLKEMVariant::MLKEM1024, sle->at(sfKEMPublicKey)))
            return fail("is not an ML-KEM-1024 encapsulation key");

        auto const account = sle->at(sfAccount);
        if (sle->key() != keylet::kemPublicKey(account).key)
            return fail("is not at the keylet of its Account");
        if (!view.exists(keylet::account(account)))
            return fail("has no Account");
    }
    return true;
}

}  // namespace xrpl
