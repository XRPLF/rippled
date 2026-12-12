#include <xrpl/basics/EnumArray.h>

#include <gtest/gtest.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

enum class Color : std::uint8_t { Red, Green, Blue };

// A scoped enumeration with the default underlying type.
enum class Level { Low, Mid, High };

enum Unscoped {};  // NOLINT(cppcoreguidelines-use-enum-class)

using Colors = EnumArray<int, 3, Color>;

//------------------------------------------------------------------------------
// Compile-time checks: the requires-clause
//------------------------------------------------------------------------------

// Whether EnumArray can be indexed by Enum, that is, whether Enum satisfies
// the requires-clause. Naming EnumArray directly with a rejected type is a
// hard error, so the check goes through a type-requirement.
template <typename Enum>
concept AcceptedAsIndex = requires { typename EnumArray<int, 3, Enum>; };

static_assert(AcceptedAsIndex<Color>);
static_assert(AcceptedAsIndex<Level>);

// Rejected: anything that is not a scoped enumeration.
static_assert(!AcceptedAsIndex<Unscoped>);
static_assert(!AcceptedAsIndex<int>);
static_assert(!AcceptedAsIndex<std::size_t>);
static_assert(!AcceptedAsIndex<std::uint8_t>);

//------------------------------------------------------------------------------
// Compile-time checks: the class
//------------------------------------------------------------------------------

// An aggregate that adds nothing to the std::array it wraps.
static_assert(std::is_aggregate_v<Colors>);
static_assert(sizeof(Colors) == sizeof(std::array<int, 3>));

// Usable wherever a range is expected.
static_assert(std::ranges::range<Colors>);
static_assert(std::ranges::range<Colors const>);

//------------------------------------------------------------------------------
// Compile-time checks: the subscript operator
//------------------------------------------------------------------------------

// Whether an Array can be subscripted with an Index.
template <typename Array, typename Index>
concept SubscriptableWith = requires { std::declval<Array>()[std::declval<Index>()]; };

// Accepts the enumeration, whatever the constness and value category of the
// array.
static_assert(SubscriptableWith<Colors&, Color>);
static_assert(SubscriptableWith<Colors const&, Color>);
static_assert(SubscriptableWith<Colors, Color>);
static_assert(SubscriptableWith<Colors const, Color>);

// Accepts nothing else: no integer, not the underlying type, and no other
// enumeration.
static_assert(!SubscriptableWith<Colors&, int>);
static_assert(!SubscriptableWith<Colors&, std::size_t>);
static_assert(!SubscriptableWith<Colors&, std::uint8_t>);
static_assert(!SubscriptableWith<Colors&, Level>);
static_assert(!SubscriptableWith<Colors&, Unscoped>);

// Forwards the constness and value category of the array to the element.
static_assert(std::same_as<decltype(std::declval<Colors&>()[Color::Red]), int&>);
static_assert(std::same_as<decltype(std::declval<Colors const&>()[Color::Red]), int const&>);
static_assert(std::same_as<decltype(std::declval<Colors>()[Color::Red]), int&&>);
static_assert(std::same_as<decltype(std::declval<Colors const>()[Color::Red]), int const&&>);

static_assert(noexcept(std::declval<Colors&>()[Color::Red]));
static_assert(noexcept(std::declval<Colors const&>()[Color::Red]));

//------------------------------------------------------------------------------
// Compile-time checks: begin, end and size
//------------------------------------------------------------------------------

// The iterators are those of the wrapped std::array, const for a const array.
static_assert(
    std::same_as<decltype(std::declval<Colors&>().begin()), std::array<int, 3>::iterator>);
static_assert(std::same_as<decltype(std::declval<Colors&>().end()), std::array<int, 3>::iterator>);
static_assert(std::same_as<
              decltype(std::declval<Colors const&>().begin()),
              std::array<int, 3>::const_iterator>);
static_assert(std::same_as<
              decltype(std::declval<Colors const&>().end()),
              std::array<int, 3>::const_iterator>);

static_assert(noexcept(std::declval<Colors&>().begin()));
static_assert(noexcept(std::declval<Colors&>().end()));
static_assert(noexcept(std::declval<Colors const&>().size()));

//------------------------------------------------------------------------------
// Compile-time checks: constant expressions
//------------------------------------------------------------------------------

// The example from the class documentation.
constexpr EnumArray<char const*, 3, Color> kColorNames{{{"red", "green", "blue"}}};

static_assert(kColorNames[Color::Red] == std::string_view{"red"});
static_assert(kColorNames[Color::Green] == std::string_view{"green"});
static_assert(kColorNames[Color::Blue] == std::string_view{"blue"});
static_assert(kColorNames.size() == 3);

// Writing through the subscript operator and iterating are also usable in
// constant expressions.
constexpr int
sumAfterWrite()
{
    Colors colors{{{1, 2, 3}}};
    colors[Color::Green] = 20;

    int sum = 0;
    for (int const value : colors)
    {
        sum += value;
    }
    return sum;
}

static_assert(sumAfterWrite() == 24);

}  // namespace

TEST(EnumArrayInitializationTest, nested_braces)
{
    Colors const colors{{{1, 2, 3}}};
    EXPECT_EQ(colors.values, (std::array<int, 3>{1, 2, 3}));
}

TEST(EnumArrayInitializationTest, brace_elision)
{
    Colors const colors{1, 2, 3};
    EXPECT_EQ(colors.values, (std::array<int, 3>{1, 2, 3}));
}

TEST(EnumArrayInitializationTest, value_initialization)
{
    Colors const colors{};
    EXPECT_EQ(colors.values, (std::array<int, 3>{0, 0, 0}));
}

TEST(EnumArraySubscriptTest, element_at_enumerator_value)
{
    Colors colors{{{10, 20, 30}}};

    EXPECT_EQ(colors[Color::Red], 10);
    EXPECT_EQ(colors[Color::Green], 20);
    EXPECT_EQ(colors[Color::Blue], 30);

    // The result refers to the element itself, not to a copy.
    EXPECT_EQ(&colors[Color::Red], &colors.values[0]);
    EXPECT_EQ(&colors[Color::Green], &colors.values[1]);
    EXPECT_EQ(&colors[Color::Blue], &colors.values[2]);
}

TEST(EnumArraySubscriptTest, write_through_reference)
{
    Colors colors{{{10, 20, 30}}};
    colors[Color::Green] = 42;
    EXPECT_EQ(colors.values, (std::array<int, 3>{10, 42, 30}));
}

TEST(EnumArraySubscriptTest, const_access)
{
    Colors const colors{{{10, 20, 30}}};
    static_assert(std::is_const_v<std::remove_reference_t<decltype(colors[Color::Blue])>>);
    EXPECT_EQ(colors[Color::Blue], 30);
    EXPECT_EQ(&colors[Color::Blue], &colors.values[2]);
}

TEST(EnumArraySubscriptTest, rvalue_access_moves_element)
{
    auto const make = [] {
        return EnumArray<std::unique_ptr<int>, 3, Color>{
            {{std::make_unique<int>(1), std::make_unique<int>(2), std::make_unique<int>(3)}},
        };
    };

    // This compiles only if subscripting an rvalue array yields an rvalue
    // element, because std::unique_ptr cannot be copied.
    std::unique_ptr<int> const taken = make()[Color::Green];

    ASSERT_NE(taken, nullptr);
    EXPECT_EQ(*taken, 2);
}

TEST(EnumArraySubscriptTest, default_underlying_type)
{
    EnumArray<std::string, 3, Level> names{{{"low", "mid", "high"}}};

    EXPECT_EQ(names[Level::Low], "low");
    EXPECT_EQ(names[Level::Mid], "mid");
    EXPECT_EQ(names[Level::High], "high");

    names[Level::Mid] += "dle";
    EXPECT_EQ(names.values[1], "middle");
}

TEST(EnumArrayIterationTest, visits_elements_in_enumerator_order)
{
    Colors const colors{{{10, 20, 30}}};

    std::vector<int> visited;
    for (int const value : colors)
    {
        visited.push_back(value);
    }

    EXPECT_EQ(visited, (std::vector<int>{10, 20, 30}));
}

TEST(EnumArrayIterationTest, mutates_through_iterators)
{
    Colors colors{{{10, 20, 30}}};

    for (int& value : colors)
    {
        value += 1;
    }

    EXPECT_EQ(colors.values, (std::array<int, 3>{11, 21, 31}));
}

TEST(EnumArrayIterationTest, begin_and_end_span_the_elements)
{
    Colors colors{{{10, 20, 30}}};

    EXPECT_EQ(&*colors.begin(), &colors.values[0]);
    EXPECT_EQ(colors.end() - colors.begin(), 3);
    EXPECT_EQ(std::accumulate(colors.begin(), colors.end(), 0), 60);
}

TEST(EnumArraySizeTest, matches_element_count)
{
    Colors const colors{};
    EXPECT_EQ(colors.size(), std::size_t{3});
    EXPECT_EQ(colors.size(), colors.values.size());
}
