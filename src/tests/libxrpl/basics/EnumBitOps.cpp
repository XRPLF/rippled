#include <xrpl/basics/EnumBitOps.h>

#include <gtest/gtest.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

// Enumerations opted in to the operators, one per fixed-width unsigned type.
// They have no enumerators: the tests build values from the underlying type.
enum class Flags8 : std::uint8_t {};
enum class Flags16 : std::uint16_t {};
enum class Flags32 : std::uint32_t {};
enum class Flags64 : std::uint64_t {};

}  // namespace

template <>
struct enum_bitops::OptIn<Flags8> : std::true_type
{
};

template <>
struct enum_bitops::OptIn<Flags16> : std::true_type
{
};

template <>
struct enum_bitops::OptIn<Flags32> : std::true_type
{
};

template <>
struct enum_bitops::OptIn<Flags64> : std::true_type
{
};

namespace {

//------------------------------------------------------------------------------
// Compile-time checks: the requires-clause of OptIn
//------------------------------------------------------------------------------

// Whether OptIn<T> can be named, that is, whether T satisfies the
// requires-clause of the primary template. Naming OptIn<T> directly for a
// rejected type is a hard error, so the check goes through a type-requirement.
template <typename T>
concept CanOptIn = requires { typename enum_bitops::OptIn<T>; };

// A scoped enumeration with underlying type U that is never opted in.
template <typename U>
struct Scoped
{
    enum class Enum : U {};
};

template <typename U>
using ScopedEnum = Scoped<U>::Enum;

enum class DefaultUnderlying {};

// NOLINTBEGIN(cppcoreguidelines-use-enum-class)
enum UnscopedFixed : std::uint32_t {};
enum UnscopedPlain {};
// NOLINTEND(cppcoreguidelines-use-enum-class)

struct Class
{
};

// Accepted: scoped enumerations whose underlying type is an unsigned integer
// type.
static_assert(CanOptIn<ScopedEnum<unsigned char>>);
static_assert(CanOptIn<ScopedEnum<unsigned short>>);
static_assert(CanOptIn<ScopedEnum<unsigned int>>);
static_assert(CanOptIn<ScopedEnum<unsigned long>>);
static_assert(CanOptIn<ScopedEnum<unsigned long long>>);
static_assert(CanOptIn<ScopedEnum<std::uint8_t>>);
static_assert(CanOptIn<ScopedEnum<std::uint16_t>>);
static_assert(CanOptIn<ScopedEnum<std::uint32_t>>);
static_assert(CanOptIn<ScopedEnum<std::uint64_t>>);

// Rejected: bool and the character types, whatever their signedness on the
// target.
static_assert(!CanOptIn<ScopedEnum<bool>>);
static_assert(!CanOptIn<ScopedEnum<char>>);
static_assert(!CanOptIn<ScopedEnum<wchar_t>>);
static_assert(!CanOptIn<ScopedEnum<char8_t>>);
static_assert(!CanOptIn<ScopedEnum<char16_t>>);
static_assert(!CanOptIn<ScopedEnum<char32_t>>);

// Rejected: signed integer types, including the default underlying type.
static_assert(!CanOptIn<ScopedEnum<signed char>>);
static_assert(!CanOptIn<ScopedEnum<short>>);
static_assert(!CanOptIn<ScopedEnum<int>>);
static_assert(!CanOptIn<ScopedEnum<long>>);
static_assert(!CanOptIn<ScopedEnum<long long>>);
static_assert(!CanOptIn<DefaultUnderlying>);

// Rejected: unscoped enumerations, even with an unsigned fixed underlying
// type.
static_assert(!CanOptIn<UnscopedFixed>);
static_assert(!CanOptIn<UnscopedPlain>);

// Rejected: types that are not enumerations.
static_assert(!CanOptIn<std::uint32_t>);
static_assert(!CanOptIn<bool>);
static_assert(!CanOptIn<Class>);
static_assert(!CanOptIn<void>);
static_assert(!CanOptIn<Flags32*>);
static_assert(!CanOptIn<Flags32&>);

//------------------------------------------------------------------------------
// Compile-time checks: BitEnum
//------------------------------------------------------------------------------

// Satisfied by the enumerations opted in above.
static_assert(enum_bitops::BitEnum<Flags8>);
static_assert(enum_bitops::BitEnum<Flags16>);
static_assert(enum_bitops::BitEnum<Flags32>);
static_assert(enum_bitops::BitEnum<Flags64>);

// Not satisfied by an enumeration that could be opted in but has not been.
static_assert(!enum_bitops::BitEnum<ScopedEnum<std::uint32_t>>);

// Not satisfied, and not ill-formed, for types that OptIn rejects.
static_assert(!enum_bitops::BitEnum<ScopedEnum<bool>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<char>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<wchar_t>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<char8_t>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<char16_t>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<char32_t>>);
static_assert(!enum_bitops::BitEnum<ScopedEnum<int>>);
static_assert(!enum_bitops::BitEnum<UnscopedFixed>);
static_assert(!enum_bitops::BitEnum<std::uint32_t>);
static_assert(!enum_bitops::BitEnum<Class>);
static_assert(!enum_bitops::BitEnum<void>);

//------------------------------------------------------------------------------
// Compile-time checks: the operators
//------------------------------------------------------------------------------

// Whether every operator is available for T, is noexcept, and returns T (T&
// for the compound assignment forms).
template <typename T>
concept HasBitOps = requires(T a, T b, T& r) {
    { a & b } noexcept -> std::same_as<T>;
    { a | b } noexcept -> std::same_as<T>;
    { a ^ b } noexcept -> std::same_as<T>;
    { ~a } noexcept -> std::same_as<T>;
    { r &= b } noexcept -> std::same_as<T&>;
    { r |= b } noexcept -> std::same_as<T&>;
    { r ^= b } noexcept -> std::same_as<T&>;
};

static_assert(HasBitOps<Flags8>);
static_assert(HasBitOps<Flags16>);
static_assert(HasBitOps<Flags32>);
static_assert(HasBitOps<Flags64>);

// No operators without an opt-in, and none for types that cannot opt in.
static_assert(!HasBitOps<ScopedEnum<std::uint32_t>>);
static_assert(!HasBitOps<ScopedEnum<bool>>);
static_assert(!HasBitOps<ScopedEnum<char8_t>>);
static_assert(!HasBitOps<ScopedEnum<int>>);

// Whether any binary operator accepts operands of types L and R.
template <typename L, typename R>
concept Combinable = requires(L lhs, R rhs) { lhs & rhs; } ||
    requires(L lhs, R rhs) { lhs | rhs; } || requires(L lhs, R rhs) { lhs ^ rhs; };

// Both operands must have the same enumeration type: no mixing with the
// underlying type or with another opted-in enumeration.
static_assert(Combinable<Flags32, Flags32>);
static_assert(!Combinable<Flags32, std::uint32_t>);
static_assert(!Combinable<std::uint32_t, Flags32>);
static_assert(!Combinable<Flags32, Flags16>);

// The operators are usable in constant expressions and match a fixed truth
// table that does not depend on the built-in operators.
template <typename E>
constexpr bool
matchesTruthTable()
{
    using U = std::underlying_type_t<E>;

    constexpr E a{0b1100};
    constexpr E b{0b1010};
    constexpr E notA{static_cast<U>(std::numeric_limits<U>::max() - 0b1100)};

    E andAssigned = a;
    andAssigned &= b;
    E orAssigned = a;
    orAssigned |= b;
    E xorAssigned = a;
    xorAssigned ^= b;

    return (a & b) == E{0b1000} && (a | b) == E{0b1110} && (a ^ b) == E{0b0110} && ~a == notA &&
        andAssigned == E{0b1000} && orAssigned == E{0b1110} && xorAssigned == E{0b0110};
}

static_assert(matchesTruthTable<Flags8>());
static_assert(matchesTruthTable<Flags16>());
static_assert(matchesTruthTable<Flags32>());
static_assert(matchesTruthTable<Flags64>());

//------------------------------------------------------------------------------
// Run-time checks: each operator against the built-in operator
//------------------------------------------------------------------------------

// Bit patterns from which the operands for the types wider than std::uint8_t
// are built. They cover both extremes and alternating patterns, so that every
// bit position is set in some operands and clear in others. The last two are
// asymmetric: their bytes differ, so a result with its bytes out of order
// does not go unnoticed.
constexpr std::array<std::uint16_t, 8> bitPatterns{
    0x0000,
    0xFFFF,
    0x5555,
    0xAAAA,
    0x0F0F,
    0xF0F0,
    0x3D7F,
    0x1234,
};

// Returns a value of type U made of repeated copies of `pattern`.
template <std::unsigned_integral U>
    requires(sizeof(U) >= sizeof(std::uint16_t))
constexpr U
fill(std::uint16_t pattern)
{
    U value{0};
    for (std::size_t i = 0; i < sizeof(U); i += sizeof(pattern))
    {
        value = static_cast<U>((value << 16) | U{pattern});
    }
    return value;
}

// Nothing else checks how the operands are built.
static_assert(fill<std::uint64_t>(0x3D7F) == 0x3D7F3D7F3D7F3D7F);

// Returns the operand values to test for underlying type U. For std::uint8_t
// that is every value, so its tests cover every combination of operands. For
// the wider types it is each bit pattern repeated to fill the type, plus the
// lowest bit alone and the highest bit alone, which no repeated pattern can
// produce.
template <std::unsigned_integral U>
std::vector<U>
operandValues()
{
    std::vector<U> values;
    if constexpr (std::same_as<U, std::uint8_t>)
    {
        for (unsigned value = 0; value <= 0xFF; ++value)
        {
            values.push_back(static_cast<U>(value));
        }
    }
    else
    {
        for (std::uint16_t const pattern : bitPatterns)
        {
            values.push_back(fill<U>(pattern));
        }
        values.push_back(U{1});
        values.push_back(static_cast<U>(U{1} << (std::numeric_limits<U>::digits - 1)));
    }
    return values;
}

// Describes the operands of a comparison, for failure messages.
template <std::unsigned_integral U>
std::string
operands(U lhs, U rhs)
{
    return std::format("lhs={:#x} rhs={:#x}", lhs, rhs);
}

template <std::unsigned_integral U>
std::string
operand(U value)
{
    return std::format("operand={:#x}", value);
}

// Names each instantiation after its underlying type: uint8, uint16, ...
struct EnumBitopsTestNames
{
    template <typename E>
    static std::string
    GetName(int)  // NOLINT(readability-identifier-naming)
    {
        return std::format("uint{}", std::numeric_limits<std::underlying_type_t<E>>::digits);
    }
};

}  // namespace

// Each test computes the expected result with the built-in operator on the
// underlying type, then applies the operator under test to the same values as
// enumerations and compares the underlying value of the result. A test stops
// at its first mismatch, because the std::uint8_t tests cover 65,536 operand
// pairs.
template <typename E>
struct EnumBitopsTest : ::testing::Test
{
};

using EnumBitopsTestTypes = ::testing::Types<Flags8, Flags16, Flags32, Flags64>;
TYPED_TEST_SUITE(EnumBitopsTest, EnumBitopsTestTypes, EnumBitopsTestNames);

TYPED_TEST(EnumBitopsTest, bitwise_and)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U const expected = static_cast<U>(lhs & rhs);
            E const actual = E{lhs} & E{rhs};
            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
        }
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_or)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U const expected = static_cast<U>(lhs | rhs);
            E const actual = E{lhs} | E{rhs};
            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
        }
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_xor)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U const expected = static_cast<U>(lhs ^ rhs);
            E const actual = E{lhs} ^ E { rhs };
            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
        }
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_complement)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    for (U const value : operandValues<U>())
    {
        // For the narrow types the built-in operator promotes to int, so the
        // result is converted back to the underlying type.
        U const expected = static_cast<U>(~value);
        E const actual = ~E{value};
        ASSERT_EQ(std::to_underlying(actual), expected) << operand(value);
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_and_assignment)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U expected = lhs;
            expected &= rhs;

            E actual{lhs};
            E const& result = (actual &= E{rhs});

            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
            ASSERT_EQ(&result, &actual) << operands(lhs, rhs);
        }
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_or_assignment)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U expected = lhs;
            expected |= rhs;

            E actual{lhs};
            E const& result = (actual |= E{rhs});

            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
            ASSERT_EQ(&result, &actual) << operands(lhs, rhs);
        }
    }
}

TYPED_TEST(EnumBitopsTest, bitwise_xor_assignment)
{
    using E = TypeParam;
    using U = std::underlying_type_t<E>;

    auto const values = operandValues<U>();
    for (U const lhs : values)
    {
        for (U const rhs : values)
        {
            U expected = lhs;
            expected ^= rhs;

            E actual{lhs};
            E const& result = (actual ^= E{rhs});

            ASSERT_EQ(std::to_underlying(actual), expected) << operands(lhs, rhs);
            ASSERT_EQ(&result, &actual) << operands(lhs, rhs);
        }
    }
}
