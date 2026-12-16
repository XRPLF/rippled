#pragma once

#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>

#include <cstddef>
#include <functional>
#include <map>
#include <memory>

namespace xrpl {

/**
 * Holds transactions which were deferred to the next pass of consensus.
 *
 * "Canonical" refers to the order in which transactions are applied.
 *
 * - Puts transactions from the same account in SeqProxy order
 */
// VFALCO TODO rename to SortedTxSet
class CanonicalTXSet : public CountedObject<CanonicalTXSet>
{
private:
    class Key
    {
    public:
        Key(UInt256 const& account, SeqProxy seqProx, UInt256 const& id)
            : account_(account), txId_(id), seqProxy_(seqProx)
        {
        }

        friend bool
        operator<(Key const& lhs, Key const& rhs);

        friend bool
        operator>(Key const& lhs, Key const& rhs)
        {
            return rhs < lhs;
        }

        friend bool
        operator<=(Key const& lhs, Key const& rhs)
        {
            return !(lhs > rhs);
        }

        friend bool
        operator>=(Key const& lhs, Key const& rhs)
        {
            return !(lhs < rhs);
        }

        friend bool
        operator==(Key const& lhs, Key const& rhs)
        {
            return lhs.txId_ == rhs.txId_;
        }

        [[nodiscard]] UInt256 const&
        getAccount() const
        {
            return account_;
        }

        [[nodiscard]] UInt256 const&
        getTXID() const
        {
            return txId_;
        }

    private:
        UInt256 account_;
        UInt256 txId_;
        SeqProxy seqProxy_;
    };

    friend bool
    operator<(Key const& lhs, Key const& rhs);

    // Calculate the salted key for the given account
    [[nodiscard]] UInt256
    accountKey(AccountID const& account) const;

public:
    using const_iterator = std::map<Key, std::shared_ptr<STTx const>>::const_iterator;

public:
    explicit CanonicalTXSet(LedgerHash const& saltHash) : salt_(saltHash)
    {
    }

    void
    insert(std::shared_ptr<STTx const> txn);

    // Pops the next transaction on account that follows seqProx in the
    // sort order.  Normally called when a transaction is successfully
    // applied to the open ledger so the next transaction can be resubmitted
    // without waiting for ledger close.
    //
    // The return value is often null, when an account has no more
    // transactions.
    std::shared_ptr<STTx const>
    popAcctTransaction(std::shared_ptr<STTx const> const& tx);

    /**
     * @return How many transactions the set holds from @p account.
     */
    [[nodiscard]] std::size_t
    accountTxCount(AccountID const& account) const;

    /**
     * Erases the transactions from @p account for which @p pred returns true.
     *
     * @return How many transactions were erased.
     */
    std::size_t
    eraseAccountTxsIf(AccountID const& account, std::function<bool(STTx const&)> const& pred);

    void
    reset(LedgerHash const& salt)
    {
        salt_ = salt;
        map_.clear();
    }

    const_iterator
    erase(const_iterator const& it)
    {
        return map_.erase(it);
    }

    [[nodiscard]] const_iterator
    begin() const
    {
        return map_.begin();
    }

    [[nodiscard]] const_iterator
    end() const
    {
        return map_.end();
    }

    [[nodiscard]] size_t
    size() const
    {
        return map_.size();
    }
    [[nodiscard]] bool
    empty() const
    {
        return map_.empty();
    }

    [[nodiscard]] UInt256 const&
    key() const
    {
        return salt_;
    }

private:
    // The first transaction from the account whose salted key is @p effectiveAccount, if any.
    [[nodiscard]] const_iterator
    accountBegin(UInt256 const& effectiveAccount) const;

    // Past the last transaction from the account whose salted key is @p effectiveAccount.
    [[nodiscard]] const_iterator
    accountEnd(UInt256 const& effectiveAccount) const;

    std::map<Key, std::shared_ptr<STTx const>> map_;

    // Used to salt the accounts so people can't mine for low account numbers
    UInt256 salt_;
};

}  // namespace xrpl
