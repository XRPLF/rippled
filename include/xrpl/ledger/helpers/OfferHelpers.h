#pragma once

#include <xrpl/basics/base_uint.h>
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

/**
 * Remove an offer from its domain book and keep it in the open book (see
 * offerRemoveFromDomainBook) if it is still a hybrid offer. An offer that is
 * gone or no longer hybrid is left unchanged.
 *
 * A domain book walk records the hybrid offers it removed from the domain
 * book, and this applies the same change to another view.
 *
 * @param view The ApplyView to modify.
 * @param offerIndex The key of the offer.
 *
 * @return tesSUCCESS if the offer was moved or there was nothing to move,
 *         otherwise an error code.
 */
[[nodiscard]] TER
offerMoveToOpenBook(ApplyView& view, UInt256 const& offerIndex);

}  // namespace xrpl
