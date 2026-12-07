#pragma once

#include <xrpl/basics/Slice.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace xrpl::detail {

/**
 * The bytes of a key: a byte string of any size that does not change.
 *
 * A copy has the same bytes as its source. A copy cannot fail.
 */
class KeyBytes
{
private:
    // The object holds a string of this size or smaller. A longer string is
    // in an array that all copies share.
    static constexpr std::size_t kInlineSize = 33;

    std::shared_ptr<std::uint8_t const[]> heap_;
    std::size_t size_;
    std::uint8_t inline_[kInlineSize]{};

public:
    /**
     * Copy the bytes of a slice.
     *
     * @param bytes The bytes to hold. The slice can be empty.
     */
    explicit KeyBytes(Slice const& bytes);

    // There are no move members: a move is a copy, so the source of a move
    // keeps its bytes.
    KeyBytes(KeyBytes const&) noexcept = default;
    KeyBytes&
    operator=(KeyBytes const&) noexcept = default;

    /**
     * The first byte of the string.
     *
     * @return A pointer that is valid until this object is assigned to or
     *         destroyed. Never null.
     */
    [[nodiscard]] std::uint8_t const*
    data() const noexcept
    {
        return heap_ ? heap_.get() : inline_;
    }

    /**
     * The number of bytes in the string.
     *
     * @return The size in bytes.
     */
    [[nodiscard]] std::size_t
    size() const noexcept
    {
        return size_;
    }
};

static_assert(sizeof(KeyBytes) <= 64);
static_assert(std::is_nothrow_copy_constructible_v<KeyBytes>);
static_assert(std::is_nothrow_copy_assignable_v<KeyBytes>);

}  // namespace xrpl::detail
