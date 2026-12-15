#include <xrpl/ledger/entries/MPTokenIssuanceEntry.h>

#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
std::int64_t
MPTokenIssuanceEntry<ViewT>::maxAmount() const
{
    return maxMPTAmount(this->sleRef());
}

template <typename ViewT>
Rate
MPTokenIssuanceEntry<ViewT>::transferRate() const
{
    // The fee is 0-50,000 tenths of a basis point (0-50%) and the rate is
    // 1,000,000,000-1,500,000,000. The rate is 1,000,000,000 + 10,000 * fee.
    // For example, a 50% fee is 50,000 tenths of a basis point, so the rate is
    // 1,000,000,000 + 500,000,000 = 1,500,000,000.
    if (this->sleRef().isFieldPresent(sfTransferFee))
    {
        auto const fee = this->sleRef().at(sfTransferFee);
        XRPL_ASSERT(
            fee <= kMaxTransferFee, "xrpl::MPTokenIssuanceEntry::transferRate : fee is too large");
        return Rate{1'000'000'000u + (10'000 * fee)};
    }

    return kParityRate;
}

template <typename ViewT>
STAmount
MPTokenIssuanceEntry<ViewT>::issuerFundsToSelfIssue() const
{
    MPTIssue const issue{this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer)};
    auto const available = availableAmount();
    return this->readView().balanceHookSelfIssueMPT(issue, available);
}

template <typename ViewT>
void
MPTokenIssuanceEntry<ViewT>::issuerSelfDebitHook(std::uint64_t amount)
    requires Base::kIsWritable
{
    MPTIssue const issue{this->sleRef().at(sfSequence), this->sleRef().at(sfIssuer)};
    auto const available = availableAmount();
    this->applyView().issuerSelfDebitHookMPT(issue, amount, available);
}

template class MPTokenIssuanceEntry<ReadView>;
template class MPTokenIssuanceEntry<ApplyView>;

}  // namespace xrpl
