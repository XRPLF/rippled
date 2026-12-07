#include <xrpl/protocol/detail/SecretKeyBytes.h>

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
// array that the object alone owns.
constexpr std::size_t kSecretKeyBytesInObject = 32;

// Empty, one byte, the two sizes at the limit of the object, and a long key.
constexpr std::size_t kSecretKeyBytesSizes[] = {0, 1, 32, 33, 2'560};

std::vector<std::uint8_t>
secretKeyBytesInput(std::size_t size, std::uint8_t first = 7)
{
    std::vector<std::uint8_t> input(size);
    for (std::size_t i = 0; i != size; ++i)
        input[i] = static_cast<std::uint8_t>(first + (i * 31));
    return input;
}

std::vector<std::uint8_t>
secretKeyBytesContent(xrpl::detail::SecretKeyBytes const& bytes)
{
    return {bytes.data(), bytes.data() + bytes.size()};
}

}  // namespace

TEST(SecretKeyBytes, holds_the_bytes_of_the_input)
{
    for (auto const size : kSecretKeyBytesSizes)
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto input = secretKeyBytesInput(size);
        auto const expected = input;
        xrpl::detail::SecretKeyBytes const bytes{makeSlice(input)};

        EXPECT_EQ(bytes.size(), size);
        ASSERT_NE(bytes.data(), nullptr);
        EXPECT_EQ(secretKeyBytesContent(bytes), expected);

        // The object does not refer to the input.
        for (auto& byte : input)
            byte ^= 0xFF;
        EXPECT_EQ(secretKeyBytesContent(bytes), expected);
    }
}

TEST(SecretKeyBytes, copy_is_equal_and_owns_its_bytes)
{
    for (auto const size : kSecretKeyBytesSizes)
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = secretKeyBytesInput(size);
        xrpl::detail::SecretKeyBytes const bytes{makeSlice(input)};
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization) the test is the copy
        xrpl::detail::SecretKeyBytes const copy{bytes};

        EXPECT_EQ(copy.size(), size);
        EXPECT_EQ(secretKeyBytesContent(copy), input);
        EXPECT_EQ(secretKeyBytesContent(bytes), input);
        EXPECT_NE(copy.data(), bytes.data());
    }
}

TEST(SecretKeyBytes, copy_assignment_gives_the_bytes_of_the_source)
{
    auto const shortInput = secretKeyBytesInput(kSecretKeyBytesInObject, 1);
    auto const longInput = secretKeyBytesInput(2'560, 2);
    auto const otherLongInput = secretKeyBytesInput(33, 3);
    xrpl::detail::SecretKeyBytes const shortBytes{makeSlice(shortInput)};
    xrpl::detail::SecretKeyBytes const longBytes{makeSlice(longInput)};

    xrpl::detail::SecretKeyBytes toShort{makeSlice(longInput)};
    toShort = shortBytes;
    EXPECT_EQ(secretKeyBytesContent(toShort), shortInput);
    EXPECT_NE(toShort.data(), shortBytes.data());
    EXPECT_EQ(secretKeyBytesContent(shortBytes), shortInput);

    xrpl::detail::SecretKeyBytes toLong{makeSlice(shortInput)};
    toLong = longBytes;
    EXPECT_EQ(secretKeyBytesContent(toLong), longInput);
    EXPECT_NE(toLong.data(), longBytes.data());
    EXPECT_EQ(secretKeyBytesContent(longBytes), longInput);

    xrpl::detail::SecretKeyBytes longToLong{makeSlice(otherLongInput)};
    longToLong = longBytes;
    EXPECT_EQ(secretKeyBytesContent(longToLong), longInput);
    EXPECT_NE(longToLong.data(), longBytes.data());
    EXPECT_EQ(secretKeyBytesContent(longBytes), longInput);
}

TEST(SecretKeyBytes, self_assignment_keeps_the_bytes)
{
    for (auto const size : {kSecretKeyBytesInObject, std::size_t{2'560}})
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = secretKeyBytesInput(size);

        xrpl::detail::SecretKeyBytes copied{makeSlice(input)};
        auto const& copySelf = copied;
        copied = copySelf;
        EXPECT_EQ(secretKeyBytesContent(copied), input);

        xrpl::detail::SecretKeyBytes moved{makeSlice(input)};
        auto& moveSelf = moved;
        moved = std::move(moveSelf);
        EXPECT_EQ(secretKeyBytesContent(moved), input);
    }
}

TEST(SecretKeyBytes, move_leaves_the_source_as_32_zero_bytes)
{
    std::vector<std::uint8_t> const movedFrom(32, 0);

    for (auto const size : kSecretKeyBytesSizes)
    {
        SCOPED_TRACE(std::to_string(size) + " bytes");
        auto const input = secretKeyBytesInput(size);

        xrpl::detail::SecretKeyBytes constructedFrom{makeSlice(input)};
        xrpl::detail::SecretKeyBytes const constructed{std::move(constructedFrom)};
        EXPECT_EQ(secretKeyBytesContent(constructed), input);
        // NOLINTNEXTLINE(bugprone-use-after-move) the test reads the source of the move
        EXPECT_EQ(secretKeyBytesContent(constructedFrom), movedFrom);

        for (auto const targetSize : {kSecretKeyBytesInObject, std::size_t{2'560}})
        {
            SCOPED_TRACE("target of " + std::to_string(targetSize) + " bytes");
            auto const targetInput = secretKeyBytesInput(targetSize, 9);
            xrpl::detail::SecretKeyBytes assignedFrom{makeSlice(input)};
            xrpl::detail::SecretKeyBytes assigned{makeSlice(targetInput)};
            assigned = std::move(assignedFrom);
            EXPECT_EQ(secretKeyBytesContent(assigned), input);
            // NOLINTNEXTLINE(bugprone-use-after-move) the test reads the source of the move
            EXPECT_EQ(secretKeyBytesContent(assignedFrom), movedFrom);
        }
    }
}
