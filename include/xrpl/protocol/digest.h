#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/crypto/secure_erase.h>

#include <boost/endian/conversion.hpp>

#include <openssl/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace xrpl {

namespace detail {

/**
 * @brief Frees an OpenSSL digest context.
 */
struct EvpMdCtxDeleter
{
    /**
     * @brief Free a context. OpenSSL clears the hash state before it releases the memory.
     *
     * @param ctx The context. May be null.
     */
    void
    operator()(EVP_MD_CTX* ctx) const noexcept;
};

using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

}  // namespace detail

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
 * The state is inside the object, so the hasher needs no heap and a copy continues the same
 * message.
 */
struct Ripemd160Hasher
{
private:
    static constexpr std::size_t kBlockSize = 64;

    // The initial value of the algorithm.
    static constexpr auto kInitialWords =
        std::to_array<std::uint32_t>({0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0});

    // The chaining value.
    std::array<std::uint32_t, kInitialWords.size()> words_ = kInitialWords;

    // The bytes of the current block that are not processed yet.
    std::array<unsigned char, kBlockSize> buffer_{};

    // The number of bytes appended so far. Messages stay below 2^61 bytes.
    std::uint64_t length_ = 0;

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 20>;

    /**
     * @brief Start a new message.
     */
    Ripemd160Hasher() = default;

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
 * The hasher owns an OpenSSL digest context on the heap, which holds the state. The hasher can be
 * moved but not copied. A moved-from hasher can only be destroyed or assigned to. OpenSSL clears
 * the state when the hasher is destroyed.
 *
 * @note If memory runs out while the hasher starts, the constructor throws std::bad_alloc. Any
 *       other OpenSSL failure stops the process with logicError, with the OpenSSL error text in
 *       the message. The hasher never returns a wrong digest.
 */
struct Sha512Hasher
{
private:
    detail::EvpMdCtxPtr ctx_;

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 64>;

    /**
     * @brief Start a new message.
     *
     * @throws std::bad_alloc If memory runs out.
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
 * The hasher owns an OpenSSL digest context on the heap, which holds the state. The hasher can be
 * moved but not copied. A moved-from hasher can only be destroyed or assigned to. OpenSSL clears
 * the state when the hasher is destroyed.
 *
 * @note If memory runs out while the hasher starts, the constructor throws std::bad_alloc. Any
 *       other OpenSSL failure stops the process with logicError, with the OpenSSL error text in
 *       the message. The hasher never returns a wrong digest.
 */
struct Sha256Hasher
{
private:
    detail::EvpMdCtxPtr ctx_;

public:
    static constexpr auto kEndian = boost::endian::order::native;

    using ResultType = std::array<std::uint8_t, 32>;

    /**
     * @brief Start a new message.
     *
     * @throws std::bad_alloc If memory runs out.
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
 * The SHA-512 hasher clears its state when it is destroyed, for both values of Secure.
 *
 * @tparam Secure If true, the hasher also clears its temporary copy of the full SHA-512 digest.
 */
template <bool Secure>
struct BasicSha512HalfHasher
{
private:
    Sha512Hasher h_;

public:
    static constexpr auto kEndian = boost::endian::order::big;

    using ResultType = UInt256;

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
        auto digest = Sha512Hasher::ResultType(h_);
        auto const half = ResultType::fromVoid(digest.data());
        if constexpr (Secure)
            secureErase(digest.data(), digest.size());
        return half;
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
