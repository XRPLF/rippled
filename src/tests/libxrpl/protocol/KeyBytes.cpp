#include <xrpl/protocol/detail/KeyBytes.h>

#include <xrpl/basics/Slice.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

// A string of this size or smaller is in the object. A longer string is in an
// array that all copies share.
constexpr std::size_t kKeyBytesInObject = 33;

// Empty, one byte, the two sizes at the limit of the object, and two sizes of
// long keys.
constexpr std::size_t kKeyBytesSizes[] = {0, 1, 33, 34, 1'312, 46'593};

std::vector<std::uint8_t>
keyBytesInput(std::size_t size, std::uint8_t first = 7)
{
    std::vector<std::uint8_t> input(size);
    for (std::size_t i = 0; i != size; ++i)
        input[i] = static_cast<std::uint8_t>(first + (i * 31));
    return input;
}

std::vector<std::uint8_t>
keyBytesContent(xrpl::detail::KeyBytes const& bytes)
{
    return {bytes.data(), bytes.data() + bytes.size()};
}

}  // namespace

TEST(KeyBytes, holds_the_bytes_of_the_input)
{
    for (auto const size : kKeyBytesSizes)
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto input = keyBytesInput(size);
        auto const expected = input;
        xrpl::detail::KeyBytes const bytes{makeSlice(input)};

        EXPECT_EQ(bytes.size(), size);
        ASSERT_NE(bytes.data(), nullptr);
        EXPECT_EQ(keyBytesContent(bytes), expected);

        // The object does not refer to the input.
        for (auto& byte : input)
            byte ^= 0xFF;
        EXPECT_EQ(keyBytesContent(bytes), expected);
    }
}

TEST(KeyBytes, copy_is_equal)
{
    for (auto const size : kKeyBytesSizes)
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = keyBytesInput(size);
        xrpl::detail::KeyBytes const bytes{makeSlice(input)};
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization) the test is the copy
        xrpl::detail::KeyBytes const copy{bytes};

        EXPECT_EQ(copy.size(), size);
        EXPECT_EQ(keyBytesContent(copy), input);
        EXPECT_EQ(keyBytesContent(bytes), input);

        if (size > kKeyBytesInObject)
        {
            EXPECT_EQ(copy.data(), bytes.data());
        }
        else
        {
            EXPECT_NE(copy.data(), bytes.data());
        }
    }
}

TEST(KeyBytes, copy_assignment_gives_the_bytes_of_the_source)
{
    auto const shortInput = keyBytesInput(kKeyBytesInObject, 1);
    auto const longInput = keyBytesInput(1'312, 2);
    xrpl::detail::KeyBytes const shortBytes{makeSlice(shortInput)};
    xrpl::detail::KeyBytes const longBytes{makeSlice(longInput)};

    xrpl::detail::KeyBytes toLong{makeSlice(shortInput)};
    toLong = longBytes;
    EXPECT_EQ(keyBytesContent(toLong), longInput);
    EXPECT_EQ(toLong.data(), longBytes.data());
    EXPECT_EQ(keyBytesContent(longBytes), longInput);

    xrpl::detail::KeyBytes toShort{makeSlice(longInput)};
    toShort = shortBytes;
    EXPECT_EQ(keyBytesContent(toShort), shortInput);
    EXPECT_NE(toShort.data(), shortBytes.data());
    EXPECT_EQ(keyBytesContent(shortBytes), shortInput);
}

TEST(KeyBytes, self_assignment_keeps_the_bytes)
{
    for (auto const size : {kKeyBytesInObject, std::size_t{1'312}})
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = keyBytesInput(size);
        xrpl::detail::KeyBytes bytes{makeSlice(input)};

        auto const& self = bytes;
        bytes = self;
        EXPECT_EQ(keyBytesContent(bytes), input);
    }
}

TEST(KeyBytes, move_keeps_the_bytes_of_the_source)
{
    for (auto const size : {kKeyBytesInObject, std::size_t{46'593}})
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = keyBytesInput(size);

        // NOLINTNEXTLINE(misc-const-correctness) a const source cannot show a move
        xrpl::detail::KeyBytes constructedFrom{makeSlice(input)};
        // NOLINTNEXTLINE(performance-move-const-arg) the test shows that a move is a copy
        xrpl::detail::KeyBytes const constructed{std::move(constructedFrom)};
        EXPECT_EQ(keyBytesContent(constructed), input);
        // NOLINTNEXTLINE(bugprone-use-after-move) the test reads the source of the move
        EXPECT_EQ(keyBytesContent(constructedFrom), input);

        // NOLINTNEXTLINE(misc-const-correctness) a const source cannot show a move
        xrpl::detail::KeyBytes assignedFrom{makeSlice(input)};
        xrpl::detail::KeyBytes assigned{Slice{}};
        // NOLINTNEXTLINE(performance-move-const-arg) the test shows that a move is a copy
        assigned = std::move(assignedFrom);
        EXPECT_EQ(keyBytesContent(assigned), input);
        // NOLINTNEXTLINE(bugprone-use-after-move) the test reads the source of the move
        EXPECT_EQ(keyBytesContent(assignedFrom), input);
    }
}
