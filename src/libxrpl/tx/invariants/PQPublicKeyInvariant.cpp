#include <xrpl/tx/invariants/PQPublicKeyInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

namespace xrpl {

void
ValidPQPublicKey::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const& sle = after ? after : before;
    if (!sle || sle->getType() != ltPQ_PUBLIC_KEY)
        return;

    touched_ = true;
    if (!isDelete)
        live_.push_back(after);
}

bool
ValidPQPublicKey::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (!touched_)
        return true;

    auto const fail = [&j](char const* why) {
        JLOG(j.fatal()) << "Invariant failed: PQPublicKey " << why;
        return false;
    };

    if (!pq::isEnabled(view.rules()))
        return fail("changed while QuantumUOV is disabled");

    for (auto const& sle : live_)
    {
        auto const type = pq::keyTypeFromByte(sle->at(sfPQPublicKeyType));
        if (!type)
            return fail("has an unknown key type");

        auto const data = sle->at(sfPQPublicKeyData);
        if (data.size() != pq::publicKeyBytes(*type))
            return fail("has key data of the wrong size");

        auto const keyID = pq::calcAccountID(makeSlice(pq::makeInlineKey(*type, data)));
        if (sle->key() != keylet::pqPublicKey(keyID).key)
            return fail("is not at the keylet of its key id");

        auto const owner = sle->at(~sfOwner);
        if (!owner || !view.exists(keylet::account(*owner)))
            return fail("has no Owner account");
    }

    return true;
}

}  // namespace xrpl
