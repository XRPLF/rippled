#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
class OracleEntry : public SLEBase<ViewT, ltORACLE>
{
public:
    using Base = SLEBase<ViewT, ltORACLE>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    /**
     * Resolves an Oracle entry from the view.
     *
     * @param account The account that owns the Oracle.
     * @param documentID The Oracle's document ID.
     * @param view The view to resolve the entry against.
     * @param j The journal to log to.
     */
    explicit OracleEntry(
        AccountID const& account,
        std::uint32_t documentID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::oracle(account, documentID), view, j)
    {
    }

    /**
     * Returns the number of owner reserves this Oracle holds, based on the
     * size of its PriceDataSeries.
     *
     * @throws std::logic_error if exists() is false.
     *
     * @return The number of owner reserves: kMinOracleReserveCount, or
     *         kMaxOracleReserveCount if the PriceDataSeries size exceeds
     *         kOracleReserveCountThreshold.
     */
    [[nodiscard]] std::uint32_t
    reserveCount() const;

    /**
     * Removes this Oracle from its owner's directory, releases its owner
     * reserves, and erases it from the view. The owner is read from sfOwner.
     *
     * @note Requires a writable view.
     *
     * @return tesSUCCESS on success; tecINTERNAL if the entry or its owner's
     *         AccountRoot does not exist; tefBAD_LEDGER if the entry is not in
     *         its owner's directory.
     */
    [[nodiscard]] TER
    removeFromLedger()
        requires Base::kIsWritable;
};

using OracleEntryR = OracleEntry<ReadView>;
using OracleEntryW = OracleEntry<ApplyView>;

}  // namespace xrpl
