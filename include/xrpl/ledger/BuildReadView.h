#pragma once

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

namespace xrpl {

/**
 * A view of a ledger that parses each entry once.
 *
 * `Ledger::read` walks the state map and parses the entry on every call, and
 * `Ledger::succ` walks the state map on every call. The transactions of one
 * ledger mostly read the same entries (order books, AMM pools), and a payment
 * reads them again on every liquidity pass. This view keeps what the ledger
 * returned and returns it again.
 *
 * Each cache holds at most `maxEntries` keys, so a ledger that reads a very
 * large number of distinct entries cannot make the build hold them all in
 * memory. Once a cache is full it keeps the keys it has and answers other keys
 * from the ledger, without caching, exactly as if there were no cache.
 *
 * The ledger must not be modified while the view is in use. The view is not
 * thread safe: unlike `CachedView`, it has no lock and shares nothing, so
 * other threads cannot slow down the one that builds the ledger.
 */
class BuildReadView final : public ReadView
{
public:
    /**
     * The most keys each cache holds when [ledger_build] max_cached_items
     * is not set. A parsed entry costs about 1.9 KB, so a full entry cache
     * is roughly 475 MB; a successor costs about 100 bytes.
     */
    static constexpr std::size_t kDefaultMaxEntries = 250'000;

    using EntryMapType = HardenedHashMap<key_type, SLE::const_pointer>;
    using SuccessorMapType = HardenedHashMap<key_type, std::optional<key_type>>;

private:
    std::reference_wrapper<Ledger const> base_;  ///< The ledger every read goes to
    std::size_t const maxEntries_;               ///< Most keys each cache holds
    mutable EntryMapType entries_;               ///< By key; nullptr if no such entry
    mutable SuccessorMapType successors_;        ///< Next key, if any

    SLE::const_pointer
    entry(key_type const& key) const
    {
        if (auto const it = entries_.find(key); it != entries_.end())
            return it->second;

        auto sle = base_.get().read(keylet::unchecked(key));
        if (entries_.size() < maxEntries_)
            entries_.emplace(key, sle);

        return sle;
    }

    std::optional<key_type>
    successor(key_type const& key) const
    {
        if (auto const it = successors_.find(key); it != successors_.end())
            return it->second;

        auto next = base_.get().succ(key);
        if (successors_.size() < maxEntries_)
            successors_.emplace(key, next);

        return next;
    }

public:
    BuildReadView(Ledger const& base, std::size_t maxEntries) : base_(base), maxEntries_(maxEntries)
    {
    }

    BuildReadView(BuildReadView const&) = delete;
    BuildReadView&
    operator=(BuildReadView const&) = delete;

    [[nodiscard]] LedgerHeader const&
    header() const override
    {
        return base_.get().header();
    }

    [[nodiscard]] bool
    open() const override
    {
        return base_.get().open();
    }

    [[nodiscard]] Fees const&
    fees() const override
    {
        return base_.get().fees();
    }

    [[nodiscard]] Rules const&
    rules() const override
    {
        return base_.get().rules();
    }

    [[nodiscard]] bool
    exists(Keylet const& keylet) const override
    {
        // Like Ledger::exists, the type is not checked. An entry that has
        // not been read is not parsed just to answer this.
        if (auto const it = entries_.find(keylet.key); it != entries_.end())
            return it->second != nullptr;

        return base_.get().exists(keylet);
    }

    [[nodiscard]] std::optional<key_type>
    succ(key_type const& key, std::optional<key_type> const& last = std::nullopt) const override
    {
        auto const next = successor(key);
        if (!next || (last && *next >= *last))
            return std::nullopt;

        return next;
    }

    [[nodiscard]] SLE::const_pointer
    read(Keylet const& keylet) const override
    {
        auto sle = entry(keylet.key);
        if (!sle || !keylet.check(*sle))
            return nullptr;

        return sle;
    }

    [[nodiscard]] std::unique_ptr<SlesType::IterBase>
    slesBegin() const override
    {
        return base_.get().slesBegin();
    }

    [[nodiscard]] std::unique_ptr<SlesType::IterBase>
    slesEnd() const override
    {
        return base_.get().slesEnd();
    }

    [[nodiscard]] std::unique_ptr<SlesType::IterBase>
    slesUpperBound(key_type const& key) const override
    {
        return base_.get().slesUpperBound(key);
    }

    [[nodiscard]] std::unique_ptr<TxsType::IterBase>
    txsBegin() const override
    {
        return base_.get().txsBegin();
    }

    [[nodiscard]] std::unique_ptr<TxsType::IterBase>
    txsEnd() const override
    {
        return base_.get().txsEnd();
    }

    [[nodiscard]] bool
    txExists(key_type const& key) const override
    {
        return base_.get().txExists(key);
    }

    [[nodiscard]] TxType
    txRead(key_type const& key) const override
    {
        return base_.get().txRead(key);
    }
};

}  // namespace xrpl
