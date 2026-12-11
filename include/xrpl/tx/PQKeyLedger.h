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

#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>

#include <memory>
#include <optional>

/**
 * Reads of the PQPublicKey ledger entry, which PQKeySet publishes.
 *
 * Every function here reads nothing unless pq::isEnabled holds for the
 * view's rules, so a UOV reference resolves only under QuantumUOV.
 */
namespace xrpl::pqkey {

/**
 * The PQPublicKey entry of a key id.
 *
 * @param view The ledger to read.
 * @param id The key id.
 * @return The entry, or nullptr when the view holds none or UOV is not enabled.
 */
std::shared_ptr<SLE const>
read(ReadView const& view, AccountID const& id);

/**
 * The key form stored for a key id.
 *
 * @param view The ledger to read.
 * @param id The key id.
 * @return 0xF0, the type byte and the key, or std::nullopt when there is no
 *         entry or its type is unknown.
 */
std::optional<Blob>
readInlineKey(ReadView const& view, AccountID const& id);

/**
 * A lookup for STTx::checkSign that resolves references against a ledger.
 *
 * @param view The ledger to read. It must outlive the returned function.
 * @return The lookup.
 */
STTx::PQKeyLookup
makeLookup(ReadView const& view);

}  // namespace xrpl::pqkey
