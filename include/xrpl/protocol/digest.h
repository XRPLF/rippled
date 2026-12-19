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
 * @brief Gives an OpenSSL digest context back when its hasher ends.
 *
 * A context that belongs to a cache goes into the cache of the current thread, which holds at most
 * one context for each algorithm. A context without a cache, and a context that does not fit into
 * the cache, is freed.
 */
struct EvpMdCtxDeleter
{
    /**
     * @brief The per-thread cache that takes a context back.
     */
    enum class Cache : std::uint8_t { None, Sha256, Sha512 };

    Cache cache{Cache::None};

    /**
     * @brief Give a context back. A freed context is cleared by OpenSSL before its memory is
     *        released. A cached context is not cleared.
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
 * @brief Tells a SHA-512 hasher whether to clear its state when it is destroyed.
 */
enum class SecureHashing : bool { No = false, Yes };

/**
 * @brief SHA-512 digest.
 *
 * The hasher owns an OpenSSL digest context on the heap, which holds the state. The hasher can be
 * moved but not copied. A moved-from hasher can only be destroyed or assigned to.
 *
 * On Linux, when a hasher ends, its context goes into a cache of the thread that destroys the
 * hasher, and the next hasher of that thread takes it. The cache holds one context. A hasher that
 * is not secure leaves its state, which includes bytes of the message, in the cached context until
 * a later hasher of that thread overwrites it. A secure hasher never caches its context, so OpenSSL
 * clears the state when the hasher is destroyed.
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
     * @brief Start a new message.
     *
     * @param secure If Yes, the context is never cached, so OpenSSL clears the state when the
     *        hasher is destroyed.
     * @throws std::bad_alloc If memory runs out.
     */
    explicit Sha512Hasher(SecureHashing secure);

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
 * moved but not copied. A moved-from hasher can only be destroyed or assigned to.
 *
 * On Linux, when a hasher ends, its context goes into a cache of the thread that destroys the
 * hasher, and the next hasher of that thread takes it. The cache holds one context. A finished
 * hasher leaves the digest state in the cached context until the next hasher starts. It does not
 * leave the bytes of the message, because OpenSSL erases them when the hasher finishes. So do not
 * use this hasher for a secret message whose digest is also secret. The library uses it for the
 * Base58 checksum of tokens, which include seeds. There, the state that stays is the double digest,
 * and the first 4 bytes of that digest are the public checksum.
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
 * @tparam Secure If true, the SHA-512 context is never cached, so the state is cleared when the
 *         hasher is destroyed, and the hasher also clears its temporary copy of the full SHA-512
 *         digest.
 */
template <bool Secure>
struct BasicSha512HalfHasher
{
private:
    Sha512Hasher h_{Secure ? SecureHashing::Yes : SecureHashing::No};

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
