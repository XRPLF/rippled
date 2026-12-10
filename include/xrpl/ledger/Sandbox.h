#pragma once

#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/RawView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/detail/ApplyViewBase.h>

namespace xrpl {

/**
 * Discardable, editable view to a ledger.
 *
 * A sandbox built on an ApplyView inherits the flags and the transaction of
 * the base.
 *
 * @note Presented as ApplyView to clients.
 */
class Sandbox : public detail::ApplyViewBase
{
public:
    Sandbox() = delete;
    Sandbox(Sandbox const&) = delete;
    Sandbox&
    operator=(Sandbox&&) = delete;
    Sandbox&
    operator=(Sandbox const&) = delete;

    Sandbox(Sandbox&&) = default;

    Sandbox(ReadView const* base, ApplyFlags flags) : ApplyViewBase(base, flags)
    {
    }

    Sandbox(ApplyView const* base) : ApplyViewBase(base, base->flags(), base->tx())
    {
    }

    void
    apply(RawView& to)
    {
        items_.apply(to);
        applyPersistent(to);
    }
};

}  // namespace xrpl
