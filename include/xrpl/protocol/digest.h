#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/crypto/secure_erase.h>

#include <boost/endian/conversion.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace xrpl {

/**
 * Message digest functions used in the codebase
 *
 * @note These are modeled to meet the requirements of `Hasher` in the
 *       `hash_append` interface, discussed in proposal:
 *
 *       N3980 "Types Don't Know #"
 *       http://www.open-std.org/jtc1/sc22/wg21/docs/papers/2014/n3980.html
 */

//------------------------------------------------------------------------------

/**
 * @brief RIPEMD-160 digest.
 *
 * The state is a fixed-size buffer inside the object, so the hasher needs no heap and a copy
 * continues the same message.
 */
struct Ripemd160Hasher
{
private:
    alignas(std::uint64_t) unsigned char ctx_[96]{};

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 20>;

    /**
     * @brief Start a new message.
     */
    Ripemd160Hasher();

    /**
     * @brief Append bytes to the message.
     *
     * @param data The bytes to append. May be null if size is zero.
     * @param size The number of bytes to append.
     */
    void
    operator()(void const* data, std::size_t size) noexcept;

    /**
     * @brief Finish the message and return its digest.
     *
     * @return The RIPEMD-160 digest of all bytes appended so far.
     * @note The hasher is finished afterwards. Do not append to it or convert it again.
     */
    explicit
    operator ResultType() noexcept;
};

/**
 * @brief SHA-512 digest.
 *
 * The state is a fixed-size buffer inside the object, so the hasher needs no heap and a copy
 * continues the same message.
 */
struct Sha512Hasher
{
private:
    alignas(std::uint64_t) unsigned char ctx_[216]{};

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 64>;

    /**
     * @brief Start a new message.
     */
    Sha512Hasher();

    /**
     * @brief Append bytes to the message.
     *
     * @param data The bytes to append. May be null if size is zero.
     * @param size The number of bytes to append.
     */
    void
    operator()(void const* data, std::size_t size) noexcept;

    /**
     * @brief Finish the message and return its digest.
     *
     * @return The SHA-512 digest of all bytes appended so far.
     * @note The hasher is finished afterwards. Do not append to it or convert it again.
     */
    explicit
    operator ResultType() noexcept;
};

/**
 * @brief SHA-256 digest.
 *
 * The state is a fixed-size buffer inside the object, so the hasher needs no heap and a copy
 * continues the same message.
 */
struct Sha256Hasher
{
private:
    alignas(std::uint64_t) unsigned char ctx_[112]{};

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 32>;

    /**
     * @brief Start a new message.
     */
    Sha256Hasher();

    /**
     * @brief Append bytes to the message.
     *
     * @param data The bytes to append. May be null if size is zero.
     * @param size The number of bytes to append.
     */
    void
    operator()(void const* data, std::size_t size) noexcept;

    /**
     * @brief Finish the message and return its digest.
     *
     * @return The SHA-256 digest of all bytes appended so far.
     * @note The hasher is finished afterwards. Do not append to it or convert it again.
     */
    explicit
    operator ResultType() noexcept;
};

//------------------------------------------------------------------------------

/**
 * Returns the RIPEMD-160 digest of the SHA256 hash of the message.
 *
 * This operation is used to compute the 160-bit identifier
 * representing an XRPL account, from a message. Typically the
 * message is the public key of the account - which is not
 * stored in the account root.
 *
 * The same computation is used regardless of the cryptographic
 * scheme implied by the public key. For example, the public key
 * may be an ed25519 public key or a secp256k1 public key. Support
 * for new cryptographic systems may be added, using the same
 * formula for calculating the account identifier.
 *
 * Meets the requirements of Hasher (in hash_append)
 */
struct RipeshaHasher
{
private:
    Sha256Hasher h_;

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 20>;

    /**
     * @brief Append bytes to the message.
     *
     * @param data The bytes to append. May be null if size is zero.
     * @param size The number of bytes to append.
     */
    void
    operator()(void const* data, std::size_t size) noexcept
    {
        h_(data, size);
    }

    /**
     * @brief Finish the message and return its digest.
     *
     * @return The RIPEMD-160 digest of the SHA-256 digest of all bytes appended so far.
     */
    explicit
    operator ResultType() noexcept
    {
        auto const d0 = Sha256Hasher::ResultType(h_);
        Ripemd160Hasher rh;
        rh(d0.data(), d0.size());
        return Ripemd160Hasher::ResultType(rh);
    }
};

//------------------------------------------------------------------------------

namespace detail {

/**
 * Returns the SHA512-Half digest of a message.
 *
 * The SHA512-Half is the first 256 bits of the
 * SHA-512 digest of the message.
 *
 * @tparam Secure If true, the destructor clears the hasher state with secureErase.
 */
template <bool Secure>
struct BasicSha512HalfHasher
{
private:
    Sha512Hasher h_;

public:
    static constexpr auto kEndian = boost::endian::order::big;

    using ResultType = UInt256;

    ~BasicSha512HalfHasher()
    {
        erase(std::integral_constant<bool, Secure>{});
    }

    /**
     * @brief Append bytes to the message.
     *
     * @param data The bytes to append. May be null if size is zero.
     * @param size The number of bytes to append.
     */
    void
    operator()(void const* data, std::size_t size) noexcept
    {
        h_(data, size);
    }

    /**
     * @brief Finish the message and return its digest.
     *
     * @return The first 256 bits of the SHA-512 digest of all bytes appended so far.
     */
    explicit
    operator ResultType() noexcept
    {
        auto const digest = Sha512Hasher::ResultType(h_);
        return ResultType::fromVoid(digest.data());
    }

private:
    /**
     * @brief Keep the hasher state, for the non-secure hasher.
     */
    void
    erase(std::false_type)
    {
    }

    /**
     * @brief Clear the hasher state, for the secure hasher.
     */
    void
    erase(std::true_type)
    {
        secureErase(&h_, sizeof(h_));
    }
};

}  // namespace detail

using Sha512HalfHasher = detail::BasicSha512HalfHasher<false>;

// secure version
using Sha512HalfHasherS = detail::BasicSha512HalfHasher<true>;

//------------------------------------------------------------------------------

/**
 * Returns the SHA512-Half of a series of objects.
 *
 * @tparam Args The types of the objects, each with a hash_append overload.
 * @param args The objects to hash, in order.
 * @return The first 256 bits of the SHA-512 digest of the objects.
 */
template <class... Args>
Sha512HalfHasher::ResultType
sha512Half(Args const&... args)
{
    Sha512HalfHasher h;
    using beast::hash_append;
    hash_append(h, args...);
    return static_cast<Sha512HalfHasher::ResultType>(h);
}

/**
 * Returns the SHA512-Half of a series of objects.
 *
 * Postconditions:
 *     Temporary memory storing copies of
 *     input messages will be cleared.
 *
 * @tparam Args The types of the objects, each with a hash_append overload.
 * @param args The objects to hash, in order.
 * @return The first 256 bits of the SHA-512 digest of the objects.
 */
template <class... Args>
Sha512HalfHasherS::ResultType
sha512HalfS(Args const&... args)
{
    Sha512HalfHasherS h;
    using beast::hash_append;
    hash_append(h, args...);
    return static_cast<Sha512HalfHasherS::ResultType>(h);
}

}  // namespace xrpl
