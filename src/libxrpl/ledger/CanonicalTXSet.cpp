#include <xrpl/ledger/CanonicalTXSet.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <utility>

namespace xrpl {

bool
operator<(CanonicalTXSet::Key const& lhs, CanonicalTXSet::Key const& rhs)
{
    if (lhs.account_ < rhs.account_)
        return true;

    if (lhs.account_ > rhs.account_)
        return false;

    if (lhs.seqProxy_ < rhs.seqProxy_)
        return true;

    if (lhs.seqProxy_ > rhs.seqProxy_)
        return false;

    return lhs.txId_ < rhs.txId_;
}

UInt256
CanonicalTXSet::accountKey(AccountID const& account) const
{
    UInt256 ret = beast::kZero;
    memcpy(ret.begin(), account.begin(), account.size());
    ret ^= salt_;
    return ret;
}

void
CanonicalTXSet::insert(std::shared_ptr<STTx const> txn)
{
    Key const key(
        accountKey(txn->getAccountID(sfAccount)), txn->getSeqProxy(), txn->getTransactionID());
    map_.emplace(key, std::move(txn));
}

std::shared_ptr<STTx const>
CanonicalTXSet::popAcctTransaction(std::shared_ptr<STTx const> const& tx)
{
    // Determining the next viable transaction for an account with Tickets:
    //
    //  1. Prioritize transactions with Sequences over transactions with
    //     Tickets.
    //
    //  2. For transactions not using Tickets, look for consecutive Sequence
    //     numbers. For transactions using Tickets, don't worry about
    //     consecutive Sequence numbers. Tickets can process out of order.
    //
    //  3. After handling all transactions with Sequences, return Tickets
    //     with the lowest Ticket ID first.
    std::shared_ptr<STTx const> result;
    UInt256 const effectiveAccount{accountKey(tx->getAccountID(sfAccount))};

    auto const seqProxy = tx->getSeqProxy();
    Key const after(effectiveAccount, seqProxy, beast::kZero);
    auto const itrNext{map_.lower_bound(after)};
    if (itrNext != map_.end() && itrNext->first.getAccount() == effectiveAccount &&
        (!itrNext->second->getSeqProxy().isSeq() ||
         itrNext->second->getSeqProxy().value() == seqProxy.value() + 1))
    {
        result = std::move(itrNext->second);
        map_.erase(itrNext);
    }

    return result;
}

CanonicalTXSet::const_iterator
CanonicalTXSet::accountBegin(UInt256 const& effectiveAccount) const
{
    // The smallest key for the account: sequences sort before tickets.
    return map_.lower_bound(Key{effectiveAccount, SeqProxy::rawSequence(0), beast::kZero});
}

CanonicalTXSet::const_iterator
CanonicalTXSet::accountEnd(UInt256 const& effectiveAccount) const
{
    // The largest key for the account: tickets sort after sequences. Searching past it rather
    // than for effectiveAccount + 1 avoids wrapping around when every bit of the key is set.
    return map_.upper_bound(
        Key{effectiveAccount,
            SeqProxy::rawTicket(std::numeric_limits<std::uint32_t>::max()),
            ~UInt256{beast::kZero}});
}

std::size_t
CanonicalTXSet::accountTxCount(AccountID const& account) const
{
    UInt256 const effectiveAccount{accountKey(account)};
    return std::distance(accountBegin(effectiveAccount), accountEnd(effectiveAccount));
}

std::size_t
CanonicalTXSet::eraseAccountTxsIf(
    AccountID const& account,
    std::function<bool(STTx const&)> const& pred)
{
    UInt256 const effectiveAccount{accountKey(account)};

    std::size_t erased = 0;
    // Erasing never invalidates the end iterator: it belongs to another account or is map_.end().
    auto const end = accountEnd(effectiveAccount);
    for (auto it = accountBegin(effectiveAccount); it != end;)
    {
        if (pred(*it->second))
        {
            it = map_.erase(it);
            ++erased;
        }
        else
        {
            ++it;
        }
    }
    return erased;
}

}  // namespace xrpl
