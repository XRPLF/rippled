#pragma once

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/basics/base_uint.h>
#include <xrpl/ledger/RawView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <boost/container/pmr/monotonic_buffer_resource.hpp>
#include <boost/container/pmr/polymorphic_allocator.hpp>

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace xrpl::detail {

// Helper class that buffers raw modifications
class RawStateTable
{
public:
    using key_type = ReadView::key_type;
    // Initial size for the monotonic_buffer_resource used for allocations
    // The size was chosen from the old `qalloc` code (which this replaces).
    // It is unclear how the size initially chosen in qalloc.
    static constexpr size_t kInitialBufferSize = kilobytes(256);

    RawStateTable()
        : monotonicResource_{
              std::make_unique<boost::container::pmr::monotonic_buffer_resource>(
                  kInitialBufferSize),
          }
        , items_{monotonicResource_.get()} {};

    RawStateTable(RawStateTable const& rhs)
        : monotonicResource_{
              std::make_unique<boost::container::pmr::monotonic_buffer_resource>(
                  kInitialBufferSize),
          }
        , items_{rhs.items_, monotonicResource_.get()}
        , erasedRuns_{std::make_unique<xrpl::Mutex<ErasedRuns>>(*rhs.erasedRuns_->lock())}
        , dropsDestroyed_{rhs.dropsDestroyed_} {};

    RawStateTable(RawStateTable&&) = default;

    RawStateTable&
    operator=(RawStateTable&&) = delete;
    RawStateTable&
    operator=(RawStateTable const&) = delete;

    void
    apply(RawView& to) const;

    [[nodiscard]] bool
    exists(ReadView const& base, Keylet const& k) const;

    [[nodiscard]] std::optional<key_type>
    succ(ReadView const& base, key_type const& key, std::optional<key_type> const& last) const;

    void
    erase(SLE::Ref sle);

    void
    insert(SLE::Ref sle);

    void
    replace(SLE::Ref sle);

    [[nodiscard]] SLE::const_pointer
    read(ReadView const& base, Keylet const& k) const;

    void
    destroyXRP(XRPAmount const& fee);

    [[nodiscard]] std::unique_ptr<ReadView::SlesType::IterBase>
    slesBegin(ReadView const& base) const;

    [[nodiscard]] std::unique_ptr<ReadView::SlesType::IterBase>
    slesEnd(ReadView const& base) const;

    [[nodiscard]] std::unique_ptr<ReadView::SlesType::IterBase>
    slesUpperBound(ReadView const& base, UInt256 const& key) const;

private:
    enum class Action {
        Erase,
        Insert,
        Replace,
    };

    class SlesIterImpl;

    struct SleAction
    {
        Action action;
        SLE::pointer sle;

        // Constructor needed for emplacement in std::map
        SleAction(Action action, SLE::pointer sle) : action(action), sle(std::move(sle))
        {
        }
    };

    // Use boost::pmr functionality instead of the std::pmr
    // functions b/c clang does not support pmr yet (as-of 9/2020)
    using ItemsT = std::map<
        key_type,
        SleAction,
        std::less<>,
        boost::container::pmr::polymorphic_allocator<std::pair<key_type const, SleAction>>>;
    // monotonic_resource_ must outlive `items_`. Make a pointer so it may be
    // easily moved.
    std::unique_ptr<boost::container::pmr::monotonic_buffer_resource> monotonicResource_;
    ItemsT items_;

    // Memo of contiguous runs of erased base keys, so succ() stays linear
    // instead of quadratic when transactions in one open ledger walk a
    // directory that earlier transactions deleted from (e.g. payments consuming
    // a deep order book). runs[a] = b means every key of `base` in (a, b] is
    // erased in items_. Facts depend only on the immutable base and on erasures,
    // so they stay valid until an erased key is re-inserted (insert() clears the
    // memo). Unlike ApplyStateTable, a published OpenView is read by several
    // threads at once and succ() writes the memo, so the map is wrapped in an
    // xrpl::Mutex that makes it unreachable without holding the lock. Held by
    // pointer so the table stays movable (xrpl::Mutex is not movable).
    using ErasedRuns = std::map<key_type, key_type>;
    std::unique_ptr<xrpl::Mutex<ErasedRuns>> erasedRuns_ =
        std::make_unique<xrpl::Mutex<ErasedRuns>>();

    XRPAmount dropsDestroyed_{0};
};

}  // namespace xrpl::detail
