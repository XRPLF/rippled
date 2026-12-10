#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>

namespace xrpl {

/**
 * Options for offerDelete().
 */
struct OfferDeleteOptions
{
    EraseMode eraseMode = EraseMode::Normal;
};

/**
 * Delete an offer.
 *
 * Requirements:
 *     The offer must exist.
 *     The caller must have already checked permissions.
 *
 * @param view The ApplyView to modify.
 * @param sle The offer to delete.
 * @param j Journal for logging.
 * @param options Options for the delete.
 *
 * @return tesSUCCESS on success, otherwise an error code.
 */
// [[nodiscard]] // nodiscard commented out so Flow, BookTip and others compile.
TER
offerDelete(ApplyView& view, SLE::Ref sle, beast::Journal j, OfferDeleteOptions options = {});

/**
 * Remove a hybrid offer from its domain book and keep it in the open book as
 * a regular offer.
 *
 * The offer loses sfDomainID, sfAdditionalBooks and lsfHybrid, and its
 * sfBookDirectory and sfBookNode point at the open book entry. The owner
 * directory and the owner count are unchanged.
 *
 * Requirements:
 *     The offer must be a hybrid offer with one entry in sfAdditionalBooks.
 *
 * @param view The ApplyView to modify.
 * @param sle The hybrid offer.
 *
 * @return tesSUCCESS on success, otherwise an error code.
 */
[[nodiscard]] TER
offerRemoveFromDomainBook(ApplyView& view, SLE::Ref sle);

}  // namespace xrpl
