/*
    This file is part of xahaud: https://github.com/Xahau/xahaud
    Copyright (c) 2026 XRPL Labs

    Permission to use, copy, modify, and/or distribute this software for any
    purpose  with  or without fee is hereby granted, provided that the above
    copyright notice and this permission notice appear in all copies.

    THE  SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
    WITH  REGARD  TO  THIS  SOFTWARE  INCLUDING  ALL  IMPLIED  WARRANTIES  OF
    MERCHANTABILITY  AND  FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
    ANY  SPECIAL ,  DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
    WHATSOEVER  RESULTING  FROM  LOSS  OF USE, DATA OR PROFITS, WHETHER IN AN
    ACTION  OF  CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
    OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
//==============================================================================

#include <xrpl/tx/PQKeyLedger.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>

#include <memory>
#include <optional>

namespace xrpl::pqkey {

std::shared_ptr<SLE const>
read(ReadView const& view, AccountID const& id)
{
    if (!pq::isEnabled(view.rules()))
        return nullptr;
    return view.read(keylet::pqPublicKey(id));
}

std::optional<Blob>
readInlineKey(ReadView const& view, AccountID const& id)
{
    auto const sle = read(view, id);
    if (!sle)
        return std::nullopt;
    auto const type = pq::keyTypeFromByte(sle->at(sfPQPublicKeyType));
    if (!type)
        return std::nullopt;
    return pq::makeInlineKey(*type, sle->at(sfPQPublicKeyData));
}

STTx::PQKeyLookup
makeLookup(ReadView const& view)
{
    return [&view](AccountID const& id) { return readInlineKey(view, id); };
}

}  // namespace xrpl::pqkey
