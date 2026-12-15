#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <optional>

namespace xrpl {

template <typename ViewT>
class PayChannelEntry : public SLEBase<ViewT, ltPAYCHAN>
{
public:
    using Base = SLEBase<ViewT, ltPAYCHAN>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit PayChannelEntry(
        AccountID const& src,
        AccountID const& dst,
        SeqProxy const& seq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::payChannel(src, dst, seq), view, j)
    {
    }

    /**
     * Determine whether this payment channel has expired, that is, whether
     * its CancelAfter or Expiration time is in the past relative to the
     * view's parent close time.
     *
     * @return @c true if either time field is set and in the past; @c false
     *         otherwise.
     *
     * @note With fixCleanup3_2_0, the comparison uses @c after(), which is
     *       strict; before it, a time equal to the parent close time counts
     *       as expired.
     * @throws std::logic_error if the entry does not exist.
     */
    [[nodiscard]] bool
    isExpired() const;

    /**
     * Closes this payment channel: returns its remaining funds to the
     * channel's source account, removes it from the source's and (if
     * present) the destination's owner directories, decrements the source's
     * owner count, and erases the channel from the ledger.
     *
     * @return tesSUCCESS on success; tefBAD_LEDGER if a directory removal
     *         fails; tefINTERNAL if the source account SLE cannot be found.
     *
     * @note On tesSUCCESS, the entry is empty (the SLE is erased from the
     *       view), so any further access to it throws.
     *
     * @throws std::logic_error if the entry does not exist.
     */
    [[nodiscard]] TER
    removeFromLedger()
        requires Base::kIsWritable;

private:
    /**
     * Determine whether a time field is set and in the past relative to the
     * view's parent close time.
     *
     * @param timeField  The optional timestamp (seconds since the XRP Ledger
     *                   epoch). If empty, returns false.
     * @return           @c true if @p timeField is set and in the past;
     *                   @c false otherwise.
     */
    [[nodiscard]] bool
    isPast(std::optional<std::uint32_t> timeField) const;
};

using PayChannelEntryR = PayChannelEntry<ReadView>;
using PayChannelEntryW = PayChannelEntry<ApplyView>;

}  // namespace xrpl
