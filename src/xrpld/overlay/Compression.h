#pragma once

#include <xrpl/basics/CompressionAlgorithms.h>
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <cstddef>
#include <cstdint>

namespace xrpl::compression {

constexpr std::size_t kHeaderBytes = 6;
constexpr std::size_t kHeaderBytesCompressed = 10;

static_assert(
    kHeaderBytesCompressed == kHeaderBytes + sizeof(std::uint32_t),
    "a compressed header is the plain header plus the 32-bit inflated size");

/**
 * The largest payload size a header can express. parseMessageHeader masks the field with this.
 */
constexpr std::uint32_t kMaxPayloadBytes = 0x03FFFFFF;

/**
 * The greatest expansion ratio the LZ4 block format can encode: a block spends at least one byte of
 * input per 255 bytes of output. 64-bit so a product with a 32-bit wire size cannot wrap.
 *
 * The bound is strict, so no valid block reaches it. A sequence carrying k length-extension bytes
 * costs k + 3 bytes of input and yields at most 255k + 18 bytes of output, and
 * (255k + 18) / (k + 3) < 255 for every k. The most compressible input there is, 64MB of one
 * repeated byte, measures 254.99.
 */
constexpr std::uint64_t kMaxLZ4Expansion = 255;

// All values other than 'none' must have the high bit. The low order four bits
// must be 0.
enum class Algorithm : std::uint8_t { None = 0x00, LZ4 = 0x90 };

enum class Compressed : std::uint8_t { On, Off };

/**
 * Decompress input stream.
 * @tparam InputStream ZeroCopyInputStream
 * @param in Input source stream
 * @param inSize Size of compressed data
 * @param decompressed Buffer to hold decompressed message
 * @param decompressedSize Size of the decompressed buffer
 * @param algorithm Compression algorithm type
 * @return Size of decompressed data or zero if failed to decompress
 */
template <typename InputStream>
std::size_t
decompress(
    InputStream& in,
    std::size_t inSize,
    std::uint8_t* decompressed,
    std::size_t decompressedSize,
    Algorithm algorithm = Algorithm::LZ4)
{
    try
    {
        if (algorithm == Algorithm::LZ4)
        {
            return xrpl::compression_algorithms::lz4Decompress(
                in, inSize, decompressed, decompressedSize);
        }

        // LCOV_EXCL_START
        JLOG(debugLog().warn()) << "decompress: invalid compression algorithm "
                                << static_cast<int>(algorithm);
        UNREACHABLE(
            "xrpl::compression::decompress : invalid compression "
            "algorithm");
        // LCOV_EXCL_STOP
    }
    catch (...)  // NOLINT(bugprone-empty-catch)
    {
    }
    return 0;
}

/**
 * Compress input data.
 * @tparam BufferFactory Callable object or lambda.
 *     Takes the requested buffer size and returns allocated buffer pointer.
 * @param in Data to compress
 * @param inSize Size of the data
 * @param bf Compressed buffer allocator
 * @param algorithm Compression algorithm type
 * @return Size of compressed data, or zero if failed to compress
 */
template <class BufferFactory>
std::size_t
compress(
    void const* in,
    std::size_t inSize,
    BufferFactory&& bf,
    Algorithm algorithm = Algorithm::LZ4)
{
    try
    {
        if (algorithm == Algorithm::LZ4)
        {
            return xrpl::compression_algorithms::lz4Compress(
                in, inSize, std::forward<BufferFactory>(bf));
        }

        // LCOV_EXCL_START
        JLOG(debugLog().warn()) << "compress: invalid compression algorithm"
                                << static_cast<int>(algorithm);
        UNREACHABLE(
            "xrpl::compression::compress : invalid compression "
            "algorithm");
        // LCOV_EXCL_STOP
    }
    catch (...)  // NOLINT(bugprone-empty-catch)
    {
    }
    return 0;
}
}  // namespace xrpl::compression
