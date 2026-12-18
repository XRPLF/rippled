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

#include <boost/endian/conversion.hpp>

#ifndef XRPL_DIGEST_RUST
// Without the Rust kernels, SHA-256 and SHA-512 use the low-level OpenSSL functions. These are
// deprecated, but the EVP replacements are slower for the small inputs hashed here. This define
// must come before the first OpenSSL header.
#define OPENSSL_SUPPRESS_DEPRECATED
#include <openssl/sha.h>
#endif

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

#ifdef XRPL_DIGEST_RUST
// The names are the C symbols of the crates/digest Rust library.
// NOLINTBEGIN(readability-identifier-naming)
extern "C" {

/**
 * @brief Process complete 64-byte blocks with the SHA-256 compression function.
 *
 * Implemented in the crates/digest Rust library with the RustCrypto sha2 kernels, which select
 * the hardware code for the CPU at run time.
 *
 * @param state The 8 state words, updated in place.
 * @param blocks The blocks. May be null if count is zero.
 * @param count The number of blocks.
 */
void
xrpl_sha256_compress(std::uint32_t* state, unsigned char const* blocks, std::size_t count);

/**
 * @brief Process complete 128-byte blocks with the SHA-512 compression function.
 *
 * Implemented in the crates/digest Rust library with the RustCrypto sha2 kernels, which select
 * the hardware code for the CPU at run time.
 *
 * @param state The 8 state words, updated in place.
 * @param blocks The blocks. May be null if count is zero.
 * @param count The number of blocks.
 */
void
xrpl_sha512_compress(std::uint64_t* state, unsigned char const* blocks, std::size_t count);
}
// NOLINTEND(readability-identifier-naming)
#endif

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
 */
inline void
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
 */
void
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

/**
 * @brief The constants of RIPEMD-160 for the message framing.
 */
struct Ripemd160Algorithm
{
    using Word = std::uint32_t;
    static constexpr std::size_t kBlockSize = 64;
    static constexpr std::size_t kLengthSize = 8;
    static constexpr std::size_t kDigestWords = 5;
    static constexpr auto kOrder = boost::endian::order::little;
    static constexpr auto kInit = std::to_array<Word>({
        0x67452301,
        0xEFCDAB89,
        0x98BADCFE,
        0x10325476,
        0xC3D2E1F0,
    });

    /**
     * @brief Process complete blocks.
     *
     * @param state The state words, updated in place.
     * @param blocks The blocks.
     * @param count The number of blocks.
     */
    static void
    compress(Word* state, unsigned char const* blocks, std::size_t count) noexcept
    {
        for (auto i = 0uz; i < count; ++i)
            ripemd160Transform(state, blocks + (i * kBlockSize));
    }
};

#ifdef XRPL_DIGEST_RUST

// SHA-256 and SHA-512 from FIPS 180-4, "Secure Hash Standard (SHS)".

/**
 * @brief The constants of SHA-256 for the message framing.
 */
struct Sha256Algorithm
{
    using Word = std::uint32_t;
    static constexpr std::size_t kBlockSize = 64;
    static constexpr std::size_t kLengthSize = 8;
    static constexpr std::size_t kDigestWords = 8;
    static constexpr auto kOrder = boost::endian::order::big;
    static constexpr auto kInit = std::to_array<Word>({
        0x6a09e667,
        0xbb67ae85,
        0x3c6ef372,
        0xa54ff53a,
        0x510e527f,
        0x9b05688c,
        0x1f83d9ab,
        0x5be0cd19,
    });

    /**
     * @brief Process complete blocks.
     *
     * @param state The state words, updated in place.
     * @param blocks The blocks.
     * @param count The number of blocks.
     */
    static void
    compress(Word* state, unsigned char const* blocks, std::size_t count) noexcept
    {
        xrpl_sha256_compress(state, blocks, count);
    }
};

/**
 * @brief The constants of SHA-512 for the message framing.
 */
struct Sha512Algorithm
{
    using Word = std::uint64_t;
    static constexpr std::size_t kBlockSize = 128;
    static constexpr std::size_t kLengthSize = 16;
    static constexpr std::size_t kDigestWords = 8;
    static constexpr auto kOrder = boost::endian::order::big;
    static constexpr auto kInit = std::to_array<Word>({
        0x6a09e667f3bcc908,
        0xbb67ae8584caa73b,
        0x3c6ef372fe94f82b,
        0xa54ff53a5f1d36f1,
        0x510e527fade682d1,
        0x9b05688c2b3e6c1f,
        0x1f83d9abfb41bd6b,
        0x5be0cd19137e2179,
    });

    /**
     * @brief Process complete blocks.
     *
     * @param state The state words, updated in place.
     * @param blocks The blocks.
     * @param count The number of blocks.
     */
    static void
    compress(Word* state, unsigned char const* blocks, std::size_t count) noexcept
    {
        xrpl_sha512_compress(state, blocks, count);
    }
};

#endif

/**
 * @brief The state of a message that is being hashed.
 *
 * @tparam Algorithm The constants and the compression function of the hash.
 */
template <class Algorithm>
struct HashState
{
    std::array<typename Algorithm::Word, Algorithm::kInit.size()> words;
    std::array<unsigned char, Algorithm::kBlockSize> buffer;
    std::uint64_t length;  // The number of bytes appended so far. Messages stay below 2^64 bytes.
};

/**
 * @brief Start a new message in the storage of a hasher.
 *
 * @tparam Algorithm The constants and the compression function of the hash.
 * @tparam Size The size of the storage.
 * @param ctx The storage of the hasher.
 */
template <class Algorithm, std::size_t Size>
void
startMessage(unsigned char (&ctx)[Size]) noexcept
{
    using State = HashState<Algorithm>;
    static_assert(sizeof(State) <= Size);
    static_assert(alignof(State) <= alignof(std::uint64_t));
    static_assert(std::is_trivially_copyable_v<State>);
    ::new (static_cast<void*>(ctx)) State{Algorithm::kInit, {}, 0};
}

/**
 * @brief Return the state in the storage of a hasher.
 *
 * @tparam Algorithm The constants and the compression function of the hash.
 * @tparam Size The size of the storage.
 * @param ctx The storage of the hasher, after startMessage.
 * @return The state.
 */
template <class Algorithm, std::size_t Size>
HashState<Algorithm>&
stateOf(unsigned char (&ctx)[Size]) noexcept
{
    return *std::launder(reinterpret_cast<HashState<Algorithm>*>(ctx));
}

/**
 * @brief Append bytes to a message.
 *
 * @tparam Algorithm The constants and the compression function of the hash.
 * @param state The state of the message.
 * @param data The bytes to append. May be null if size is zero.
 * @param size The number of bytes to append.
 */
template <class Algorithm>
void
appendBytes(HashState<Algorithm>& state, void const* data, std::size_t size) noexcept
{
    if (size == 0)
        return;
    auto const* p = static_cast<unsigned char const*>(data);
    auto const used = static_cast<std::size_t>(state.length % Algorithm::kBlockSize);
    state.length += size;
    if (used != 0)
    {
        auto const free = Algorithm::kBlockSize - used;
        if (size < free)
        {
            std::memcpy(state.buffer.data() + used, p, size);
            return;
        }
        std::memcpy(state.buffer.data() + used, p, free);
        Algorithm::compress(state.words.data(), state.buffer.data(), 1);
        p += free;
        size -= free;
    }
    if (auto const blocks = size / Algorithm::kBlockSize; blocks != 0)
    {
        Algorithm::compress(state.words.data(), p, blocks);
        p += blocks * Algorithm::kBlockSize;
        size -= blocks * Algorithm::kBlockSize;
    }
    if (size != 0)
        std::memcpy(state.buffer.data(), p, size);
}

/**
 * @brief Pad a message, process the last blocks, and return the digest.
 *
 * The padding is the same for the three algorithms: one 0x80 byte, zero bytes, and the message
 * length in bits at the end of the last block. FIPS 180-4, "Padding the Message", describes it
 * for SHA-256 and SHA-512 (big-endian length). RIPEMD-160 stores the length little-endian.
 *
 * @tparam Algorithm The constants and the compression function of the hash.
 * @param state The state of the message. It is finished afterwards.
 * @return The digest.
 */
template <class Algorithm>
std::array<std::uint8_t, Algorithm::kDigestWords * sizeof(typename Algorithm::Word)>
finishMessage(HashState<Algorithm>& state) noexcept
{
    using boost::endian::conditional_reverse;
    using boost::endian::order;
    constexpr auto kBlock = Algorithm::kBlockSize;

    auto pos = static_cast<std::size_t>(state.length % kBlock);
    state.buffer[pos++] = 0x80;
    if (pos > kBlock - Algorithm::kLengthSize)
    {
        std::memset(state.buffer.data() + pos, 0, kBlock - pos);
        Algorithm::compress(state.words.data(), state.buffer.data(), 1);
        pos = 0;
    }
    std::memset(state.buffer.data() + pos, 0, kBlock - pos);
    // The length in bits is the byte count times 8. Its low 64 bits are in the last 8 bytes of the
    // block. The SHA-512 length field is 16 bytes wide, and its first 8 bytes get the high bits.
    std::uint64_t const bits =
        conditional_reverse<order::native, Algorithm::kOrder>(state.length << 3);
    std::memcpy(state.buffer.data() + kBlock - sizeof(bits), &bits, sizeof(bits));
    if constexpr (Algorithm::kLengthSize > sizeof(bits))
    {
        std::uint64_t const high =
            conditional_reverse<order::native, Algorithm::kOrder>(state.length >> 61);
        std::memcpy(state.buffer.data() + kBlock - Algorithm::kLengthSize, &high, sizeof(high));
    }
    Algorithm::compress(state.words.data(), state.buffer.data(), 1);

    std::array<std::uint8_t, Algorithm::kDigestWords * sizeof(typename Algorithm::Word)> digest{};
    for (auto i = 0uz; i < Algorithm::kDigestWords; ++i)
    {
        auto const word = conditional_reverse<order::native, Algorithm::kOrder>(state.words[i]);
        std::memcpy(digest.data() + (i * sizeof(word)), &word, sizeof(word));
    }
    return digest;
}

}  // namespace

//------------------------------------------------------------------------------

Ripemd160Hasher::Ripemd160Hasher()
{
    startMessage<Ripemd160Algorithm>(ctx_);
}

void
Ripemd160Hasher::operator()(void const* data, std::size_t size) noexcept
{
    appendBytes(stateOf<Ripemd160Algorithm>(ctx_), data, size);
}

Ripemd160Hasher::
operator ResultType() noexcept
{
    return finishMessage(stateOf<Ripemd160Algorithm>(ctx_));
}

//------------------------------------------------------------------------------

#ifdef XRPL_DIGEST_RUST

Sha512Hasher::Sha512Hasher()
{
    startMessage<Sha512Algorithm>(ctx_);
}

void
Sha512Hasher::operator()(void const* data, std::size_t size) noexcept
{
    appendBytes(stateOf<Sha512Algorithm>(ctx_), data, size);
}

Sha512Hasher::
operator ResultType() noexcept
{
    return finishMessage(stateOf<Sha512Algorithm>(ctx_));
}

Sha256Hasher::Sha256Hasher()
{
    startMessage<Sha256Algorithm>(ctx_);
}

void
Sha256Hasher::operator()(void const* data, std::size_t size) noexcept
{
    appendBytes(stateOf<Sha256Algorithm>(ctx_), data, size);
}

Sha256Hasher::
operator ResultType() noexcept
{
    return finishMessage(stateOf<Sha256Algorithm>(ctx_));
}

#else

Sha512Hasher::Sha512Hasher()
{
    static_assert(sizeof(SHA512_CTX) <= sizeof(ctx_));
    static_assert(alignof(SHA512_CTX) <= alignof(std::uint64_t));
    SHA512_Init(reinterpret_cast<SHA512_CTX*>(ctx_));
}

void
Sha512Hasher::operator()(void const* data, std::size_t size) noexcept
{
    SHA512_Update(reinterpret_cast<SHA512_CTX*>(ctx_), data, size);
}

Sha512Hasher::
operator ResultType() noexcept
{
    ResultType digest{};
    SHA512_Final(digest.data(), reinterpret_cast<SHA512_CTX*>(ctx_));
    return digest;
}

Sha256Hasher::Sha256Hasher()
{
    static_assert(sizeof(SHA256_CTX) <= sizeof(ctx_));
    static_assert(alignof(SHA256_CTX) <= alignof(std::uint64_t));
    SHA256_Init(reinterpret_cast<SHA256_CTX*>(ctx_));
}

void
Sha256Hasher::operator()(void const* data, std::size_t size) noexcept
{
    SHA256_Update(reinterpret_cast<SHA256_CTX*>(ctx_), data, size);
}

Sha256Hasher::
operator ResultType() noexcept
{
    ResultType digest{};
    SHA256_Final(digest.data(), reinterpret_cast<SHA256_CTX*>(ctx_));
    return digest;
}

#endif

}  // namespace xrpl
