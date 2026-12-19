// The RIPEMD-160 compression function in this file is adapted from Bitcoin Core
// (src/crypto/ripemd160.cpp, commit e5c0f0b3eeaaf4e8f8beb54616b9ca0b23d09c75), which is
// distributed under the MIT license:
//
//   Copyright (c) 2014-present The Bitcoin Core developers
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software
//   and associated documentation files (the "Software"), to deal in the Software without
//   restriction, including without limitation the rights to use, copy, modify, merge, publish,
//   distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
//   Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or
//   substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
//   BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
//   DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include <xrpl/protocol/digest.h>

#include <xrpl/basics/contract.h>
#include <xrpl/basics/sanitizers.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <boost/endian/conversion.hpp>

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <new>
#include <string>
#include <utility>

namespace xrpl {

namespace {

/**
 * @brief Read a little-endian 32-bit word.
 *
 * @param p The first of the 4 bytes.
 * @return The word.
 */
std::uint32_t
loadLittle32(unsigned char const* p) noexcept
{
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return boost::endian::little_to_native(v);
}

// RIPEMD-160, from "RIPEMD-160: A Strengthened Version of RIPEMD" (Dobbertin, Bosselaers,
// Preneel). The names left1 to left5 and right1 to right5 are the five rounds of the left and the
// right line of the compression function.

/**
 * @brief Do one step of the RIPEMD-160 compression function.
 *
 * @param a The word that receives the result.
 * @param c The word that is rotated by 10 bits.
 * @param e The word added to the result.
 * @param f The value of the round function.
 * @param x The message word.
 * @param k The round constant.
 * @param r The rotation of this step.
 * @note The additions wrap modulo 2^32 by definition of the algorithm.
 */
XRPL_NO_SANITIZE_UNSIGNED_OVERFLOW inline void
ripemdStep(
    std::uint32_t& a,
    std::uint32_t& c,
    std::uint32_t e,
    std::uint32_t f,
    std::uint32_t x,
    std::uint32_t k,
    int r) noexcept
{
    a = std::rotl(a + f + x + k, r) + e;
    c = std::rotl(c, 10);
}

/**
 * @brief Do one step of round 1 of the left line.
 *
 * @param a The word that receives the result.
 * @param b An input word of the round function.
 * @param c An input word of the round function, rotated by 10 bits.
 * @param d An input word of the round function.
 * @param e The word added to the result.
 * @param x The message word.
 * @param r The rotation of this step.
 */
inline void
left1(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, b ^ c ^ d, x, 0, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 2 of the left line.
 */
inline void
left2(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b & c) | (~b & d), x, 0x5A827999, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 3 of the left line.
 */
inline void
left3(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b | ~c) ^ d, x, 0x6ED9EBA1, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 4 of the left line.
 */
inline void
left4(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b & d) | (c & ~d), x, 0x8F1BBCDC, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 5 of the left line.
 */
inline void
left5(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, b ^ (c | ~d), x, 0xA953FD4E, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 1 of the right line.
 */
inline void
right1(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, b ^ (c | ~d), x, 0x50A28BE6, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 2 of the right line.
 */
inline void
right2(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b & d) | (c & ~d), x, 0x5C4DD124, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 3 of the right line.
 */
inline void
right3(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b | ~c) ^ d, x, 0x6D703EF3, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 4 of the right line.
 */
inline void
right4(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, (b & c) | (~b & d), x, 0x7A6D76E9, r);
}

/**
 * @copydoc left1
 * @brief Do one step of round 5 of the right line.
 */
inline void
right5(
    std::uint32_t& a,
    std::uint32_t b,
    std::uint32_t& c,
    std::uint32_t d,
    std::uint32_t e,
    std::uint32_t x,
    int r) noexcept
{
    ripemdStep(a, c, e, b ^ c ^ d, x, 0, r);
}

/**
 * @brief Process one 64-byte block with the RIPEMD-160 compression function.
 *
 * @param s The 5 state words, updated in place.
 * @param block The block.
 * @note The additions to the state words wrap modulo 2^32 by definition of the algorithm.
 */
XRPL_NO_SANITIZE_UNSIGNED_OVERFLOW void
ripemd160Transform(std::uint32_t* s, unsigned char const* block) noexcept
{
    std::array<std::uint32_t, 16> w{};
    for (auto i = 0uz; i < w.size(); ++i)
        w[i] = loadLittle32(block + (i * sizeof(std::uint32_t)));

    std::uint32_t a1 = s[0], b1 = s[1], c1 = s[2], d1 = s[3], e1 = s[4];
    std::uint32_t a2 = a1, b2 = b1, c2 = c1, d2 = d1, e2 = e1;

    left1(a1, b1, c1, d1, e1, w[0], 11);
    right1(a2, b2, c2, d2, e2, w[5], 8);
    left1(e1, a1, b1, c1, d1, w[1], 14);
    right1(e2, a2, b2, c2, d2, w[14], 9);
    left1(d1, e1, a1, b1, c1, w[2], 15);
    right1(d2, e2, a2, b2, c2, w[7], 9);
    left1(c1, d1, e1, a1, b1, w[3], 12);
    right1(c2, d2, e2, a2, b2, w[0], 11);
    left1(b1, c1, d1, e1, a1, w[4], 5);
    right1(b2, c2, d2, e2, a2, w[9], 13);
    left1(a1, b1, c1, d1, e1, w[5], 8);
    right1(a2, b2, c2, d2, e2, w[2], 15);
    left1(e1, a1, b1, c1, d1, w[6], 7);
    right1(e2, a2, b2, c2, d2, w[11], 15);
    left1(d1, e1, a1, b1, c1, w[7], 9);
    right1(d2, e2, a2, b2, c2, w[4], 5);
    left1(c1, d1, e1, a1, b1, w[8], 11);
    right1(c2, d2, e2, a2, b2, w[13], 7);
    left1(b1, c1, d1, e1, a1, w[9], 13);
    right1(b2, c2, d2, e2, a2, w[6], 7);
    left1(a1, b1, c1, d1, e1, w[10], 14);
    right1(a2, b2, c2, d2, e2, w[15], 8);
    left1(e1, a1, b1, c1, d1, w[11], 15);
    right1(e2, a2, b2, c2, d2, w[8], 11);
    left1(d1, e1, a1, b1, c1, w[12], 6);
    right1(d2, e2, a2, b2, c2, w[1], 14);
    left1(c1, d1, e1, a1, b1, w[13], 7);
    right1(c2, d2, e2, a2, b2, w[10], 14);
    left1(b1, c1, d1, e1, a1, w[14], 9);
    right1(b2, c2, d2, e2, a2, w[3], 12);
    left1(a1, b1, c1, d1, e1, w[15], 8);
    right1(a2, b2, c2, d2, e2, w[12], 6);

    left2(e1, a1, b1, c1, d1, w[7], 7);
    right2(e2, a2, b2, c2, d2, w[6], 9);
    left2(d1, e1, a1, b1, c1, w[4], 6);
    right2(d2, e2, a2, b2, c2, w[11], 13);
    left2(c1, d1, e1, a1, b1, w[13], 8);
    right2(c2, d2, e2, a2, b2, w[3], 15);
    left2(b1, c1, d1, e1, a1, w[1], 13);
    right2(b2, c2, d2, e2, a2, w[7], 7);
    left2(a1, b1, c1, d1, e1, w[10], 11);
    right2(a2, b2, c2, d2, e2, w[0], 12);
    left2(e1, a1, b1, c1, d1, w[6], 9);
    right2(e2, a2, b2, c2, d2, w[13], 8);
    left2(d1, e1, a1, b1, c1, w[15], 7);
    right2(d2, e2, a2, b2, c2, w[5], 9);
    left2(c1, d1, e1, a1, b1, w[3], 15);
    right2(c2, d2, e2, a2, b2, w[10], 11);
    left2(b1, c1, d1, e1, a1, w[12], 7);
    right2(b2, c2, d2, e2, a2, w[14], 7);
    left2(a1, b1, c1, d1, e1, w[0], 12);
    right2(a2, b2, c2, d2, e2, w[15], 7);
    left2(e1, a1, b1, c1, d1, w[9], 15);
    right2(e2, a2, b2, c2, d2, w[8], 12);
    left2(d1, e1, a1, b1, c1, w[5], 9);
    right2(d2, e2, a2, b2, c2, w[12], 7);
    left2(c1, d1, e1, a1, b1, w[2], 11);
    right2(c2, d2, e2, a2, b2, w[4], 6);
    left2(b1, c1, d1, e1, a1, w[14], 7);
    right2(b2, c2, d2, e2, a2, w[9], 15);
    left2(a1, b1, c1, d1, e1, w[11], 13);
    right2(a2, b2, c2, d2, e2, w[1], 13);
    left2(e1, a1, b1, c1, d1, w[8], 12);
    right2(e2, a2, b2, c2, d2, w[2], 11);

    left3(d1, e1, a1, b1, c1, w[3], 11);
    right3(d2, e2, a2, b2, c2, w[15], 9);
    left3(c1, d1, e1, a1, b1, w[10], 13);
    right3(c2, d2, e2, a2, b2, w[5], 7);
    left3(b1, c1, d1, e1, a1, w[14], 6);
    right3(b2, c2, d2, e2, a2, w[1], 15);
    left3(a1, b1, c1, d1, e1, w[4], 7);
    right3(a2, b2, c2, d2, e2, w[3], 11);
    left3(e1, a1, b1, c1, d1, w[9], 14);
    right3(e2, a2, b2, c2, d2, w[7], 8);
    left3(d1, e1, a1, b1, c1, w[15], 9);
    right3(d2, e2, a2, b2, c2, w[14], 6);
    left3(c1, d1, e1, a1, b1, w[8], 13);
    right3(c2, d2, e2, a2, b2, w[6], 6);
    left3(b1, c1, d1, e1, a1, w[1], 15);
    right3(b2, c2, d2, e2, a2, w[9], 14);
    left3(a1, b1, c1, d1, e1, w[2], 14);
    right3(a2, b2, c2, d2, e2, w[11], 12);
    left3(e1, a1, b1, c1, d1, w[7], 8);
    right3(e2, a2, b2, c2, d2, w[8], 13);
    left3(d1, e1, a1, b1, c1, w[0], 13);
    right3(d2, e2, a2, b2, c2, w[12], 5);
    left3(c1, d1, e1, a1, b1, w[6], 6);
    right3(c2, d2, e2, a2, b2, w[2], 14);
    left3(b1, c1, d1, e1, a1, w[13], 5);
    right3(b2, c2, d2, e2, a2, w[10], 13);
    left3(a1, b1, c1, d1, e1, w[11], 12);
    right3(a2, b2, c2, d2, e2, w[0], 13);
    left3(e1, a1, b1, c1, d1, w[5], 7);
    right3(e2, a2, b2, c2, d2, w[4], 7);
    left3(d1, e1, a1, b1, c1, w[12], 5);
    right3(d2, e2, a2, b2, c2, w[13], 5);

    left4(c1, d1, e1, a1, b1, w[1], 11);
    right4(c2, d2, e2, a2, b2, w[8], 15);
    left4(b1, c1, d1, e1, a1, w[9], 12);
    right4(b2, c2, d2, e2, a2, w[6], 5);
    left4(a1, b1, c1, d1, e1, w[11], 14);
    right4(a2, b2, c2, d2, e2, w[4], 8);
    left4(e1, a1, b1, c1, d1, w[10], 15);
    right4(e2, a2, b2, c2, d2, w[1], 11);
    left4(d1, e1, a1, b1, c1, w[0], 14);
    right4(d2, e2, a2, b2, c2, w[3], 14);
    left4(c1, d1, e1, a1, b1, w[8], 15);
    right4(c2, d2, e2, a2, b2, w[11], 14);
    left4(b1, c1, d1, e1, a1, w[12], 9);
    right4(b2, c2, d2, e2, a2, w[15], 6);
    left4(a1, b1, c1, d1, e1, w[4], 8);
    right4(a2, b2, c2, d2, e2, w[0], 14);
    left4(e1, a1, b1, c1, d1, w[13], 9);
    right4(e2, a2, b2, c2, d2, w[5], 6);
    left4(d1, e1, a1, b1, c1, w[3], 14);
    right4(d2, e2, a2, b2, c2, w[12], 9);
    left4(c1, d1, e1, a1, b1, w[7], 5);
    right4(c2, d2, e2, a2, b2, w[2], 12);
    left4(b1, c1, d1, e1, a1, w[15], 6);
    right4(b2, c2, d2, e2, a2, w[13], 9);
    left4(a1, b1, c1, d1, e1, w[14], 8);
    right4(a2, b2, c2, d2, e2, w[9], 12);
    left4(e1, a1, b1, c1, d1, w[5], 6);
    right4(e2, a2, b2, c2, d2, w[7], 5);
    left4(d1, e1, a1, b1, c1, w[6], 5);
    right4(d2, e2, a2, b2, c2, w[10], 15);
    left4(c1, d1, e1, a1, b1, w[2], 12);
    right4(c2, d2, e2, a2, b2, w[14], 8);

    left5(b1, c1, d1, e1, a1, w[4], 9);
    right5(b2, c2, d2, e2, a2, w[12], 8);
    left5(a1, b1, c1, d1, e1, w[0], 15);
    right5(a2, b2, c2, d2, e2, w[15], 5);
    left5(e1, a1, b1, c1, d1, w[5], 5);
    right5(e2, a2, b2, c2, d2, w[10], 12);
    left5(d1, e1, a1, b1, c1, w[9], 11);
    right5(d2, e2, a2, b2, c2, w[4], 9);
    left5(c1, d1, e1, a1, b1, w[7], 6);
    right5(c2, d2, e2, a2, b2, w[1], 12);
    left5(b1, c1, d1, e1, a1, w[12], 8);
    right5(b2, c2, d2, e2, a2, w[5], 5);
    left5(a1, b1, c1, d1, e1, w[2], 13);
    right5(a2, b2, c2, d2, e2, w[8], 14);
    left5(e1, a1, b1, c1, d1, w[10], 12);
    right5(e2, a2, b2, c2, d2, w[7], 6);
    left5(d1, e1, a1, b1, c1, w[14], 5);
    right5(d2, e2, a2, b2, c2, w[6], 8);
    left5(c1, d1, e1, a1, b1, w[1], 12);
    right5(c2, d2, e2, a2, b2, w[2], 13);
    left5(b1, c1, d1, e1, a1, w[3], 13);
    right5(b2, c2, d2, e2, a2, w[13], 6);
    left5(a1, b1, c1, d1, e1, w[8], 14);
    right5(a2, b2, c2, d2, e2, w[14], 5);
    left5(e1, a1, b1, c1, d1, w[11], 11);
    right5(e2, a2, b2, c2, d2, w[0], 15);
    left5(d1, e1, a1, b1, c1, w[6], 8);
    right5(d2, e2, a2, b2, c2, w[3], 13);
    left5(c1, d1, e1, a1, b1, w[15], 5);
    right5(c2, d2, e2, a2, b2, w[9], 11);
    left5(b1, c1, d1, e1, a1, w[13], 6);
    right5(b2, c2, d2, e2, a2, w[11], 11);

    std::uint32_t const t = s[0];
    s[0] = s[1] + c1 + d2;
    s[1] = s[2] + d1 + e2;
    s[2] = s[3] + e1 + a2;
    s[3] = s[4] + a1 + b2;
    s[4] = t + b1 + c2;
}

}  // namespace

//------------------------------------------------------------------------------

void
Ripemd160Hasher::operator()(void const* data, std::size_t size) noexcept
{
    if (size == 0)
        return;
    auto const* p = static_cast<unsigned char const*>(data);
    auto const used = static_cast<std::size_t>(length_ % kBlockSize);
    length_ += size;
    if (used != 0)
    {
        auto const free = kBlockSize - used;
        if (size < free)
        {
            std::memcpy(buffer_.data() + used, p, size);
            return;
        }
        std::memcpy(buffer_.data() + used, p, free);
        ripemd160Transform(words_.data(), buffer_.data());
        p += free;
        size -= free;
    }
    for (; size >= kBlockSize; p += kBlockSize, size -= kBlockSize)
        ripemd160Transform(words_.data(), p);
    if (size != 0)
        std::memcpy(buffer_.data(), p, size);
}

Ripemd160Hasher::
operator ResultType() noexcept
{
    // The padding is one 0x80 byte, zero bytes, and the message length in bits
    // (little-endian) in the last 8 bytes of the last block.
    constexpr std::size_t kLengthSize = 8;

    auto pos = static_cast<std::size_t>(length_ % kBlockSize);
    buffer_[pos++] = 0x80;
    if (pos > kBlockSize - kLengthSize)
    {
        std::memset(buffer_.data() + pos, 0, kBlockSize - pos);
        ripemd160Transform(words_.data(), buffer_.data());
        pos = 0;
    }
    std::memset(buffer_.data() + pos, 0, kBlockSize - pos);
    // The length in bits is the byte count times 8.
    std::uint64_t const bits = boost::endian::native_to_little(length_ << 3);
    static_assert(sizeof(bits) == kLengthSize);
    std::memcpy(buffer_.data() + kBlockSize - kLengthSize, &bits, sizeof(bits));
    ripemd160Transform(words_.data(), buffer_.data());

    ResultType digest{};
    static_assert(sizeof(words_) == sizeof(digest));
    for (auto i = 0uz; i < words_.size(); ++i)
    {
        auto const word = boost::endian::native_to_little(words_[i]);
        std::memcpy(digest.data() + (i * sizeof(word)), &word, sizeof(word));
    }
    return digest;
}

//------------------------------------------------------------------------------

namespace {

/**
 * @brief The errors in the OpenSSL error queue of the calling thread.
 */
struct OpenSslErrors
{
    /**
     * The text of all errors, in the order they were raised, or an empty string if none.
     */
    std::string text;

    /**
     * True if one of the errors says that a memory allocation failed.
     */
    bool outOfMemory = false;
};

/**
 * @brief Remove all errors from the OpenSSL error queue of the calling thread.
 *
 * @return The text of the errors and whether one of them is an allocation failure.
 */
OpenSslErrors
drainOpenSslErrors()
{
    OpenSslErrors errors;
    while (auto const code = ERR_get_error())
    {
        if (ERR_GET_REASON(code) == ERR_R_MALLOC_FAILURE)
            errors.outOfMemory = true;
        char buffer[256];
        ERR_error_string_n(code, buffer, sizeof(buffer));
        if (!errors.text.empty())
            errors.text += ", ";
        errors.text += buffer;
    }
    return errors;
}

/**
 * @brief Stop the process with logicError, with the OpenSSL errors in the message.
 *
 * @param what The message, without the OpenSSL errors.
 * @param errors The OpenSSL errors. By default, the errors that are in the queue now.
 */
[[noreturn]] void
failWithOpenSslErrors(std::string const& what, OpenSslErrors const& errors = drainOpenSslErrors())
{
    logicError(errors.text.empty() ? what : std::format("{}: {}", what, errors.text));
}

/**
 * @brief Fetch a digest algorithm from OpenSSL.
 *
 * @param name The OpenSSL name of the digest.
 * @return The algorithm. It is never freed, so that a hasher can also run during static
 *         destruction.
 * @throws std::bad_alloc If memory ran out.
 */
EVP_MD const*
fetchDigest(char const* name)
{
    EVP_MD const* const md = EVP_MD_fetch(nullptr, name, nullptr);
    // The first fetch runs before any test can make OpenSSL allocations fail.
    // LCOV_EXCL_START
    if (md == nullptr)
    {
        auto const errors = drainOpenSslErrors();
        if (errors.outOfMemory)
            throw std::bad_alloc();
        failWithOpenSslErrors(
            std::format(
                "Cannot fetch the OpenSSL digest {}. The OpenSSL configuration (OPENSSL_CONF) "
                "or the OpenSSL providers may be the cause",
                name),
            errors);
    }
    // LCOV_EXCL_STOP
    return md;
}

/**
 * @brief Return the SHA-256 algorithm, fetched once.
 *
 * @return The algorithm.
 * @throws std::bad_alloc If the first fetch ran out of memory.
 */
EVP_MD const*
sha256Algorithm()
{
    static EVP_MD const* const kAlgorithm = fetchDigest(OSSL_DIGEST_NAME_SHA2_256);
    return kAlgorithm;
}

/**
 * @brief Return the SHA-512 algorithm, fetched once.
 *
 * @return The algorithm.
 * @throws std::bad_alloc If the first fetch ran out of memory.
 */
EVP_MD const*
sha512Algorithm()
{
    static EVP_MD const* const kAlgorithm = fetchDigest(OSSL_DIGEST_NAME_SHA2_512);
    return kAlgorithm;
}

/**
 * @brief True if hashers give their contexts to a per-thread cache.
 *
 * The contexts of two threads must not share a cache line, because each hash writes to its
 * context. The glibc allocator gives each thread its own arena, so the contexts are apart. On
 * macOS, the contexts of threads that start together are 48 bytes apart in the allocator, and the
 * cache is slower than a new context for each hash when 8 or more threads hash at the same time.
 * No other platform was measured, so the cache is on only on Linux.
 */
#ifdef __linux__
constexpr bool kCacheContexts = true;
#else
constexpr bool kCacheContexts = false;
#endif

/**
 * @brief The cached context of one algorithm for the current thread.
 *
 * The type is trivially destructible, so it stays usable while the thread exits. The guard frees
 * the context at thread exit and closes the cache. A hasher that ends later (for example, in the
 * destructor of another thread-local object) frees its context.
 */
struct CtxCache
{
    EVP_MD_CTX* slot{nullptr};
    bool closed{false};
};

/**
 * @brief Free the context of a cache and close the cache when the thread exits.
 *
 * This is the only object of the cache with a destructor.
 */
struct CtxCacheGuard
{
    CtxCache& cache;

    /**
     * @brief Free the cached context and close the cache.
     */
    ~CtxCacheGuard()
    {
        EVP_MD_CTX_free(cache.slot);
        cache.slot = nullptr;
        cache.closed = true;
    }
};

/**
 * @brief The cache of the current thread for one algorithm.
 *
 * The cache is constant-initialized and trivially destructible, so no flow of control passes
 * through a definition of an object that was destroyed.
 */
template <detail::EvpMdCtxDeleter::Cache Cache>
constinit thread_local CtxCache gThreadCache{};

/**
 * @brief Return the cache of the current thread for one algorithm.
 *
 * @tparam Cache The algorithm of the cache.
 * @return The cache. The first call in a thread registers the thread-exit cleanup. After the
 *         cleanup ran, the cache is closed and the function returns before the definition of the
 *         guard, so the destroyed guard is never reached again.
 */
template <detail::EvpMdCtxDeleter::Cache Cache>
CtxCache&
threadCache() noexcept
{
    CtxCache& cache = gThreadCache<Cache>;
    if (!cache.closed)
    {
        thread_local CtxCacheGuard const kGuard{cache};
        static_cast<void>(&kGuard);
    }
    return cache;
}

/**
 * @brief Make a digest context and start a new message.
 *
 * A context from the cache of the current thread is started again, which resets its state.
 *
 * @tparam Cache The cache of the algorithm, or None to take a new context.
 * @param algorithm The digest algorithm.
 * @return The context. Its deleter gives the context back to the cache.
 * @throws std::bad_alloc If memory ran out. EVP_MD_CTX_new returns null only for that reason, and
 *         OpenSSL raises ERR_R_MALLOC_FAILURE when the context of the algorithm cannot be made.
 */
template <detail::EvpMdCtxDeleter::Cache Cache>
detail::EvpMdCtxPtr
startDigest(EVP_MD const* algorithm)
{
    constexpr auto kCache = kCacheContexts ? Cache : detail::EvpMdCtxDeleter::Cache::None;
    EVP_MD_CTX* raw = nullptr;
    if constexpr (kCache != detail::EvpMdCtxDeleter::Cache::None)
    {
        CtxCache& cache = threadCache<kCache>();
        raw = std::exchange(cache.slot, nullptr);
    }
    detail::EvpMdCtxPtr ctx(raw != nullptr ? raw : EVP_MD_CTX_new(), {kCache});
    if (ctx == nullptr)
    {
        // Clear the queued allocation error, so that later OpenSSL calls in this thread do not
        // report it.
        static_cast<void>(drainOpenSslErrors());
        throw std::bad_alloc();
    }
    if (EVP_DigestInit_ex2(ctx.get(), algorithm, nullptr) != 1)
    {
        auto const errors = drainOpenSslErrors();
        if (errors.outOfMemory)
            throw std::bad_alloc();
        failWithOpenSslErrors("EVP_DigestInit_ex2 failed", errors);  // LCOV_EXCL_LINE
    }
    return ctx;
}

/**
 * @brief Append bytes to the message of a digest context.
 *
 * @param ctx The context of a hasher that is not finished and not moved from.
 * @param data The bytes to append. May be null if size is zero.
 * @param size The number of bytes to append.
 */
void
appendToDigest(detail::EvpMdCtxPtr const& ctx, void const* data, std::size_t size) noexcept
{
    XRPL_ASSERT(ctx != nullptr, "xrpl::appendToDigest : hasher has a context");
    if (EVP_DigestUpdate(ctx.get(), data, size) != 1)
        failWithOpenSslErrors("EVP_DigestUpdate failed");  // LCOV_EXCL_LINE
}

/**
 * @brief Finish the message of a digest context and return its digest.
 *
 * @tparam Digest The array type for the digest of the algorithm that the context was started with.
 * @param ctx The context of a hasher that is not finished and not moved from.
 * @return The digest.
 */
template <class Digest>
Digest
finishDigest(detail::EvpMdCtxPtr const& ctx) noexcept
{
    XRPL_ASSERT(ctx != nullptr, "xrpl::finishDigest : hasher has a context");
    Digest digest{};
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), nullptr) != 1)
        failWithOpenSslErrors("EVP_DigestFinal_ex failed");  // LCOV_EXCL_LINE
    return digest;
}

}  // namespace

void
detail::EvpMdCtxDeleter::operator()(EVP_MD_CTX* ctx) const noexcept
{
    if (ctx == nullptr)
        return;
    CtxCache* target = nullptr;
    switch (cache)
    {
        case Cache::Sha256:
            target = &threadCache<Cache::Sha256>();
            break;
        case Cache::Sha512:
            target = &threadCache<Cache::Sha512>();
            break;
        case Cache::None:
            break;
    }
    if (target != nullptr && !target->closed && target->slot == nullptr)
    {
        target->slot = ctx;
    }
    else
    {
        EVP_MD_CTX_free(ctx);
    }
}

Sha512Hasher::Sha512Hasher() : Sha512Hasher(SecureHashing::No)
{
}

Sha512Hasher::Sha512Hasher(SecureHashing secure)
    : ctx_(
          secure == SecureHashing::Yes
              ? startDigest<detail::EvpMdCtxDeleter::Cache::None>(sha512Algorithm())
              : startDigest<detail::EvpMdCtxDeleter::Cache::Sha512>(sha512Algorithm()))
{
}

void
Sha512Hasher::operator()(void const* data, std::size_t size) noexcept
{
    appendToDigest(ctx_, data, size);
}

Sha512Hasher::
operator ResultType() noexcept
{
    return finishDigest<ResultType>(ctx_);
}

Sha256Hasher::Sha256Hasher()
    : ctx_(startDigest<detail::EvpMdCtxDeleter::Cache::Sha256>(sha256Algorithm()))
{
}

void
Sha256Hasher::operator()(void const* data, std::size_t size) noexcept
{
    appendToDigest(ctx_, data, size);
}

Sha256Hasher::
operator ResultType() noexcept
{
    return finishDigest<ResultType>(ctx_);
}

}  // namespace xrpl
