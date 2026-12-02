#include <xrpl/protocol/Serializer.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STVector256.h>

#include <gtest/gtest.h>
#include <helpers/ThrowsOverflow.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace xrpl;
using xrpl::test::throwsOverflow;

TEST(Serializer, add32_roundtrip)
{
    static constexpr auto kValues = std::to_array<std::int32_t>({
        std::numeric_limits<std::int32_t>::min(),
        -1,
        0,
        1,
        std::numeric_limits<std::int32_t>::max(),
    });

    for (std::int32_t const value : kValues)
    {
        Serializer s;
        s.add32(value);
        EXPECT_EQ(s.size(), 4);
        SerialIter sit(s.slice());
        EXPECT_EQ(sit.geti32(), value);
    }
}

TEST(Serializer, add64_roundtrip)
{
    static constexpr auto kValues = std::to_array<std::int64_t>({
        std::numeric_limits<std::int64_t>::min(),
        -1,
        0,
        1,
        std::numeric_limits<std::int64_t>::max(),
    });

    for (std::int64_t const value : kValues)
    {
        Serializer s;
        s.add64(value);
        EXPECT_EQ(s.size(), 8);
        SerialIter sit(s.slice());
        EXPECT_EQ(sit.geti64(), value);
    }
}

namespace {

constexpr std::string_view kDecode3ByteTooLarge =
    "decodeVLLength 3 byte: length is too large to re-encode";
constexpr std::string_view kEncodeTooLarge = "addEncoded: length is too large to encode";

/**
 * Narrow an int to a header byte. The decoder takes header bytes, while the
 * constants that describe their ranges are ints.
 *
 * @param value The byte value, in the range 0 to 255.
 * @return The value as a `std::byte`.
 */
constexpr std::byte
asByte(int value)
{
    return static_cast<std::byte>(value);
}

// Largest value a single header byte can hold.
constexpr int kMaxValueOfOneByte = Serializer::kNumberOfValuesInOneByte - 1;

/**
 * Build the three bytes of a 3 byte header for a length. This is the inverse of
 * the decoder's arithmetic, so the tests check it against a length the encoder
 * accepts before they use it for one the encoder rejects.
 *
 * @param length The length the header states. It can be above the largest
 *     length the encoder writes.
 * @return The three header bytes.
 */
std::array<std::byte, Serializer::kMaxNumberOfBytesInHeader>
makeVLHeader3(int length)
{
    int const offset = length - Serializer::kMinValueOfLengthFor3ByteHeader;
    return {
        asByte(
            Serializer::kMinValueOfFirstByteFor3ByteHeader +
            (offset / Serializer::kNumberOfValuesInTwoBytes)),
        asByte(
            (offset / Serializer::kNumberOfValuesInOneByte) % Serializer::kNumberOfValuesInOneByte),
        asByte(offset % Serializer::kNumberOfValuesInOneByte),
    };
}

/**
 * Copy header bytes into a `Blob`, so a `SerialIter` can read them.
 *
 * @param header The header bytes.
 * @return The same bytes as a `Blob`.
 */
Blob
toBlob(std::array<std::byte, Serializer::kMaxNumberOfBytesInHeader> const& header)
{
    Blob bytes;
    for (std::byte const value : header)
        bytes.push_back(std::to_integer<std::uint8_t>(value));
    return bytes;
}

/**
 * Read a length header, supplied as raw bytes, the way the deserializer does.
 *
 * @param header The header bytes.
 * @return The length the header states. Throws if the decoder rejects it.
 */
int
readVLHeader(std::array<std::byte, Serializer::kMaxNumberOfBytesInHeader> const& header)
{
    Blob const bytes = toBlob(header);
    SerialIter sit(bytes.data(), bytes.size());
    return sit.getVLDataLength();
}

}  // namespace

// A length the encoder can write must still decode to itself. These are the
// first and last length each header size covers, so they pin its boundaries.
TEST(Serializer, decode_vl_length_accepts_encodable_lengths)
{
    EXPECT_EQ(
        Serializer::decodeVLLength(asByte(Serializer::kMinValueOfLengthFor1ByteHeader)),
        Serializer::kMinValueOfLengthFor1ByteHeader);

    EXPECT_EQ(
        Serializer::decodeVLLength(asByte(Serializer::kMaxValueOfLengthFor1ByteHeader)),
        Serializer::kMaxValueOfLengthFor1ByteHeader);

    EXPECT_EQ(
        Serializer::decodeVLLength(
            asByte(Serializer::kMinValueOfFirstByteFor2ByteHeader), asByte(0)),
        Serializer::kMinValueOfLengthFor2ByteHeader);

    EXPECT_EQ(
        Serializer::decodeVLLength(
            asByte(Serializer::kMaxValueOfFirstByteFor2ByteHeader), asByte(kMaxValueOfOneByte)),
        Serializer::kMaxValueOfLengthFor2ByteHeader);

    auto const maxHeader = makeVLHeader3(Serializer::kMaxValueOfLengthFor3ByteHeader);
    EXPECT_EQ(
        Serializer::decodeVLLength(maxHeader[0], maxHeader[1], maxHeader[2]),
        Serializer::kMaxValueOfLengthFor3ByteHeader);

    // Smallest length that needs a 3 byte header.
    auto const minHeader = makeVLHeader3(Serializer::kMinValueOfLengthFor3ByteHeader);
    EXPECT_EQ(
        Serializer::decodeVLLength(minHeader[0], minHeader[1], minHeader[2]),
        Serializer::kMinValueOfLengthFor3ByteHeader);
}

// A 3 byte header can state lengths above the largest the encoder can write.
// Decoding must reject them rather than return a length that could never be
// serialized again.
TEST(Serializer, decode_vl_length_rejects_lengths_the_encoder_cannot_write)
{
    auto const firstBad = makeVLHeader3(Serializer::kMaxValueOfLengthFor3ByteHeader + 1);
    EXPECT_TRUE(throwsOverflow(
        [&firstBad] {
            static_cast<void>(Serializer::decodeVLLength(firstBad[0], firstBad[1], firstBad[2]));
        },
        kDecode3ByteTooLarge));

    // Largest length the 3 byte arithmetic can express at all, which is
    // kMaxRepresentableLength.
    EXPECT_TRUE(throwsOverflow(
        [] {
            static_cast<void>(Serializer::decodeVLLength(
                asByte(Serializer::kMaxValueOfFirstByteFor3ByteHeader),
                asByte(kMaxValueOfOneByte),
                asByte(kMaxValueOfOneByte)));
        },
        kDecode3ByteTooLarge));
}

// A first byte that means a longer header is not a 1 byte length, whichever
// longer header it means.
struct DecodeVLLengthOneByteTest : ::testing::TestWithParam<int>
{
};

TEST_P(DecodeVLLengthOneByteTest, rejects_a_first_byte_that_is_not_a_1byte_length)
{
    int const firstByte = GetParam();
    EXPECT_TRUE(throwsOverflow(
        [firstByte] { static_cast<void>(Serializer::decodeVLLength(asByte(firstByte))); },
        "decodeVLLength 1 byte: first byte is not a length"));
}

INSTANTIATE_TEST_SUITE_P(
    Serializer,
    DecodeVLLengthOneByteTest,
    ::testing::Values(
        Serializer::kMinValueOfFirstByteFor2ByteHeader,
        Serializer::kMaxValueOfFirstByteFor2ByteHeader,
        Serializer::kMinValueOfFirstByteFor3ByteHeader,
        Serializer::kMaxValueOfFirstByteFor3ByteHeader,
        kMaxValueOfOneByte));

// decodeLengthLength picks which overload above to call, so every first byte
// must map to a width, except the single value no header begins with.
TEST(Serializer, decode_length_length_maps_every_first_byte_to_a_width)
{
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMinValueOfFirstByteFor1ByteHeader)), 1);
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMaxValueOfFirstByteFor1ByteHeader)), 1);
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMinValueOfFirstByteFor2ByteHeader)), 2);
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMaxValueOfFirstByteFor2ByteHeader)), 2);
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMinValueOfFirstByteFor3ByteHeader)), 3);
    EXPECT_EQ(
        Serializer::decodeLengthLength(asByte(Serializer::kMaxValueOfFirstByteFor3ByteHeader)), 3);

    // One past the last first byte any header uses.
    EXPECT_TRUE(throwsOverflow(
        [] { static_cast<void>(Serializer::decodeLengthLength(asByte(kMaxValueOfOneByte))); },
        "decodeLengthLength: first byte does not start any header"));
}

// Each multi byte overload reads one width only, so a first byte belonging to a
// different width is refused rather than decoded against the wrong range.
TEST(Serializer, decode_vl_length_2_byte_rejects_a_first_byte_of_another_width)
{
    EXPECT_TRUE(throwsOverflow(
        [] {
            static_cast<void>(Serializer::decodeVLLength(
                asByte(Serializer::kMaxValueOfFirstByteFor1ByteHeader), asByte(0)));
        },
        "decodeVLLength 2 byte: first byte is below the range"));

    EXPECT_TRUE(throwsOverflow(
        [] {
            static_cast<void>(Serializer::decodeVLLength(
                asByte(Serializer::kMinValueOfFirstByteFor3ByteHeader), asByte(0)));
        },
        "decodeVLLength 2 byte: first byte is above the range"));
}

TEST(Serializer, decode_vl_length_3_byte_rejects_a_first_byte_of_another_width)
{
    EXPECT_TRUE(throwsOverflow(
        [] {
            static_cast<void>(Serializer::decodeVLLength(
                asByte(Serializer::kMaxValueOfFirstByteFor2ByteHeader), asByte(0), asByte(0)));
        },
        "decodeVLLength 3 byte: first byte is below the range"));

    // One past the last first byte a 3 byte header uses. The length guard would
    // also refuse this byte, so the message is what pins which check ran.
    EXPECT_TRUE(throwsOverflow(
        [] {
            static_cast<void>(
                Serializer::decodeVLLength(asByte(kMaxValueOfOneByte), asByte(0), asByte(0)));
        },
        "decodeVLLength 3 byte: first byte is above the range"));
}

// The same rejection must happen through the entry point the deserializer
// actually uses, before any payload is read.
TEST(Serializer, get_vl_data_length_rejects_lengths_the_encoder_cannot_write)
{
    auto const lastGood = makeVLHeader3(Serializer::kMaxValueOfLengthFor3ByteHeader);
    EXPECT_EQ(readVLHeader(lastGood), Serializer::kMaxValueOfLengthFor3ByteHeader);

    auto const firstBad = makeVLHeader3(Serializer::kMaxValueOfLengthFor3ByteHeader + 1);
    EXPECT_TRUE(throwsOverflow(
        [&firstBad] { static_cast<void>(readVLHeader(firstBad)); }, kDecode3ByteTooLarge));
}

// A field type reading its own length must be refused too, before it asks for
// any of the payload the length promises. STVector256 is the type of the
// sfAmendments field carried in a validation.
TEST(Serializer, field_decode_rejects_lengths_the_encoder_cannot_write)
{
    auto const firstBad = makeVLHeader3(Serializer::kMaxValueOfLengthFor3ByteHeader + 1);

    Blob const bytes = toBlob(firstBad);

    // Only the header is supplied. The length is checked before the payload is
    // read, so this message means that the length was refused. A runtime_error
    // would mean that it was accepted and the read ran off the end instead.
    SerialIter sit(bytes.data(), bytes.size());
    EXPECT_TRUE(throwsOverflow(
        [&sit] { STVector256 const oversized(sit, sfAmendments); }, kDecode3ByteTooLarge));
}

struct VLRoundTripCase
{
    std::string_view name;
    int length;
    // The header addVL must write, as literal bytes. Only the first
    // headerWidth bytes are used.
    std::size_t headerWidth;
    std::array<std::uint8_t, Serializer::kMaxNumberOfBytesInHeader> header;
};

// The header bytes are literals, not values computed from the Serializer
// constants, so a change to a constant that changes the wire format fails here.
constexpr auto kVLRoundTripCases = std::to_array<VLRoundTripCase>({
    {.name = "empty", .length = 0, .headerWidth = 1, .header = {0, 0, 0}},
    {.name = "one", .length = 1, .headerWidth = 1, .header = {1, 0, 0}},
    {.name = "max_1_byte", .length = 192, .headerWidth = 1, .header = {192, 0, 0}},
    {.name = "min_2_byte", .length = 193, .headerWidth = 2, .header = {193, 0, 0}},
    {.name = "max_2_byte", .length = 12'480, .headerWidth = 2, .header = {240, 255, 0}},
    {.name = "min_3_byte", .length = 12'481, .headerWidth = 3, .header = {241, 0, 0}},
    {.name = "mid_3_byte", .length = 20'000, .headerWidth = 3, .header = {241, 29, 95}},
    {.name = "max_3_byte", .length = 918'744, .headerWidth = 3, .header = {254, 212, 23}},
});

struct AddVLRoundTripTest : ::testing::TestWithParam<VLRoundTripCase>
{
};

// Every header size round-trips through the public encode/decode pair, and the
// encoder writes exactly the expected header followed by the payload.
TEST_P(AddVLRoundTripTest, writes_the_header_and_reads_back_the_payload)
{
    auto const& testCase = GetParam();
    auto const headerWidth = static_cast<std::ptrdiff_t>(testCase.headerWidth);

    Blob payload(static_cast<std::size_t>(testCase.length));
    for (std::size_t i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<std::uint8_t>(i);

    Serializer s;
    s.addVL(payload);

    ASSERT_EQ(s.size(), testCase.headerWidth + payload.size());
    Blob const& written = s.peekData();
    EXPECT_EQ(
        Blob(written.begin(), written.begin() + headerWidth),
        Blob(testCase.header.begin(), testCase.header.begin() + headerWidth));

    SerialIter sit(s.slice());
    EXPECT_EQ(sit.getVL(), payload);
    EXPECT_TRUE(sit.empty());
}

INSTANTIATE_TEST_SUITE_P(
    Serializer,
    AddVLRoundTripTest,
    ::testing::ValuesIn(kVLRoundTripCases),
    [](::testing::TestParamInfo<VLRoundTripCase> const& info) {
        return std::string{info.param.name};
    });

// A length the encoder cannot write must be refused at the point of writing,
// not silently truncated. Each addVL overload is checked, because each passes
// the length to the encoder in its own way.
TEST(Serializer, add_vl_rejects_lengths_above_the_largest_header)
{
    Blob const payload(
        static_cast<std::size_t>(Serializer::kMaxValueOfLengthFor3ByteHeader) + 1, 0xAB);

    {
        Serializer s;
        EXPECT_TRUE(throwsOverflow([&s, &payload] { s.addVL(payload); }, kEncodeTooLarge));
        // Refused before anything was written, so no partial header is left.
        EXPECT_EQ(s.size(), 0);
    }

    {
        // addVL(Slice) narrows the size_t size to an int.
        Serializer s;
        EXPECT_TRUE(
            throwsOverflow([&s, &payload] { s.addVL(makeSlice(payload)); }, kEncodeTooLarge));
        EXPECT_EQ(s.size(), 0);
    }

    {
        Serializer s;
        EXPECT_TRUE(throwsOverflow(
            [&s, &payload] { s.addVL(payload.data(), static_cast<int>(payload.size())); },
            kEncodeTooLarge));
        EXPECT_EQ(s.size(), 0);
    }

    {
        // STVector256::add uses the iterator overload. Use one entry more than
        // fits in the largest length.
        std::size_t const numEntries =
            (static_cast<std::size_t>(Serializer::kMaxValueOfLengthFor3ByteHeader) /
             UInt256::size()) +
            1;
        std::vector<UInt256> const entries(numEntries, UInt256{1});
        Serializer s;
        EXPECT_TRUE(throwsOverflow(
            [&s, &entries] {
                s.addVL(
                    entries.begin(),
                    entries.end(),
                    static_cast<int>(entries.size() * UInt256::size()));
            },
            kEncodeTooLarge));
        EXPECT_EQ(s.size(), 0);
    }
}

// addVL takes the length as a separate int, so a caller can pass a negative one.
// The 1 byte case accepts any length up to 192, and a negative number satisfies
// that too, so without a guard -1 would be written as a first byte of 255, which
// no header uses, and addVL would then go on to copy a negative number of bytes.
// A size too big for an int arrives here negative as well, which is why the
// message names both.
TEST(Serializer, add_vl_rejects_a_negative_length)
{
    Blob const payload(1, 0xAB);

    Serializer s;
    EXPECT_TRUE(throwsOverflow(
        [&s, &payload] { s.addVL(payload.data(), -1); },
        "addEncoded: length is negative or did not fit in an int"));

    // Refused before anything was written, so no partial header is left behind.
    EXPECT_EQ(s.size(), 0);
}
