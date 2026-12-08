#pragma once

#include <xrpl/basics/Slice.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace xrpl::detail {

/**
 * The bytes of a secret key: a byte string of any size.
 *
 * Each object owns its bytes and shares them with no other object. The
 * object erases its bytes when it is destroyed or assigned to.
 */
class SecretKeyBytes
{
private:
    // The object holds a string of this size or smaller. A longer string is
    // in an array that this object alone owns.
    static constexpr std::size_t kInlineSize = 32;

    std::unique_ptr<std::uint8_t[]> heap_;
    std::size_t size_;
    std::uint8_t inline_[kInlineSize]{};

public:
    /**
     * Copy the bytes of a slice.
     *
     * @param bytes The bytes to hold. The slice can be empty.
     * @throws std::bad_alloc if `bytes` is longer than 32 bytes and no
     *         memory is available.
     */
    explicit SecretKeyBytes(Slice const& bytes);

    /**
     * Copy the bytes of another object into bytes that this object owns.
     *
     * @param other The object to copy.
     * @throws std::bad_alloc if `other` is longer than 32 bytes and no
     *         memory is available.
     */
    SecretKeyBytes(SecretKeyBytes const& other);

    /**
     * Replace the bytes with a copy of the bytes of another object, and
     * erase the old bytes. An assignment of an object to itself does nothing.
     *
     * @param other The object to copy.
     * @return This object.
     * @throws std::bad_alloc if `other` is longer than 32 bytes and no
     *         memory is available. This object then keeps its bytes.
     */
    SecretKeyBytes&
    operator=(SecretKeyBytes const& other);

    /**
     * Take the bytes of another object.
     *
     * @param other The object to take from. It becomes 32 zero bytes.
     */
    SecretKeyBytes(SecretKeyBytes&& other) noexcept;

    /**
     * Replace the bytes with the bytes of another object, and erase the old
     * bytes. An assignment of an object to itself does nothing.
     *
     * @param other The object to take from. It becomes 32 zero bytes.
     * @return This object.
     */
    SecretKeyBytes&
    operator=(SecretKeyBytes&& other) noexcept;

    /**
     * Erase the bytes.
     */
    ~SecretKeyBytes();

    /**
     * The first byte of the string.
     *
     * @return A pointer that is valid until this object is assigned to,
     *         moved from or destroyed. Never null.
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

static_assert(sizeof(SecretKeyBytes) <= 48);
static_assert(std::is_nothrow_move_constructible_v<SecretKeyBytes>);
static_assert(std::is_nothrow_move_assignable_v<SecretKeyBytes>);

}  // namespace xrpl::detail
