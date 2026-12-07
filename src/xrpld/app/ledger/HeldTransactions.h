#pragma once

#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <memory>
#include <utility>

namespace xrpl {

/**
 * A transaction whose signer was checked against the open ledger and may sign for its account.
 *
 * Only `check` makes one, so nothing reaches `HeldTransactions` unchecked.
 */
class SignerCheckedTx
{
public:
    /**
     * Checks the signer against @p view, which should be the current open ledger.
     *
     * Signatures are not verified; the transaction must already have passed `checkValidity`.
     *
     * @return The checked transaction, or why its signer may not sign for its account.
     */
    [[nodiscard]] static std::expected<SignerCheckedTx, NotTEC>
    check(ReadView const& view, std::shared_ptr<STTx const> tx, beast::Journal j);

    [[nodiscard]] std::shared_ptr<STTx const> const&
    tx() const
    {
        return tx_;
    }

private:
    explicit SignerCheckedTx(std::shared_ptr<STTx const> tx) : tx_{std::move(tx)}
    {
    }

    std::shared_ptr<STTx const> tx_;
};

/**
 * Transactions deferred to the next open ledger, in canonical order.
 *
 * A peer can relay transactions that will never apply for free, so a network transaction is held
 * only while its account holds fewer than `maxPerAccount`, which is at least 1.
 *
 * A transaction submitted by a client of this server is local and is not limited. At each close,
 * every held transaction is retried as a network transaction, so if a local one has to be held
 * again, the limit applies to it.
 */
class HeldTransactions
{
public:
    // TxQ queues an account's first transaction even with a limit of 0, so 0 holds one as well.
    explicit HeldTransactions(std::size_t maxPerAccount)
        : maxPerAccount_{std::max<std::size_t>(maxPerAccount, 1)}
    {
    }

    /**
     * @param local Whether the transaction was submitted by a client of this server.
     * @param openLedger The current open ledger. At the limit, the account's held transactions
     *                   whose sequence or ticket it has already used are discarded first.
     * @return False if the transaction was not held because its account is at the limit.
     */
    [[nodiscard]] bool
    tryInsert(SignerCheckedTx const& tx, bool local, ReadView const& openLedger);

    /**
     * Removes every held transaction.
     *
     * @param salt Salts the order of the set left behind.
     * @return The transactions that were held.
     */
    [[nodiscard]] CanonicalTXSet
    take(LedgerHash const& salt);

    /**
     * @see CanonicalTXSet::popAcctTransaction
     */
    [[nodiscard]] std::shared_ptr<STTx const>
    popAcctTransaction(std::shared_ptr<STTx const> const& tx);

    [[nodiscard]] std::size_t
    size() const;

private:
    std::size_t const maxPerAccount_;
    Mutex<CanonicalTXSet> txSet_{CanonicalTXSet{LedgerHash{}}};
};

}  // namespace xrpl
