#include <xrpl/basics/StringUtilities.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/ToString.h>

#include <gtest/gtest.h>
#include <helpers/Named.h>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace xrpl {

class StringUtilitiesTest : public ::testing::Test
{
public:
    static void
    testUnHexSuccess(std::string const& strIn, std::string const& strExpected)
    {
        auto rv = strUnHex(strIn);
        EXPECT_TRUE(rv);

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        EXPECT_EQ(makeSlice(*rv), makeSlice(strExpected));
    }

    static void
    testUnHexFailure(std::string const& strIn)
    {
        auto const rv = strUnHex(strIn);
        EXPECT_FALSE(rv);
    }
};

TEST_F(StringUtilitiesTest, un_hex)
{
    testUnHexSuccess("526970706c6544", "RippleD");
    testUnHexSuccess("A", "\n");
    testUnHexSuccess("0A", "\n");
    testUnHexSuccess("D0A", "\r\n");
    testUnHexSuccess("0D0A", "\r\n");
    testUnHexSuccess("200D0A", " \r\n");
    testUnHexSuccess("282A2B2C2D2E2F29", "(*+,-./)");

    // Check for things which contain some or only invalid characters
    testUnHexFailure("123X");
    testUnHexFailure("V");
    testUnHexFailure("XRP");

    testUnHexFailure(std::string(2, static_cast<char>(0xFF)));
    testUnHexFailure(std::string(2, static_cast<char>(0x80)));
    testUnHexFailure(std::string(1, static_cast<char>(0xFE)));
    testUnHexFailure(std::string(1, static_cast<char>(0x80)));
    testUnHexFailure(std::string("4") + static_cast<char>(0x80));
}

// Everything a URL is expected to parse into. The components a case does not
// mention default to "absent", so each row lists only what it is about.
struct ParseUrlCase
{
    std::string_view name;
    std::string_view url;
    std::string_view scheme;
    // NOLINTBEGIN(readability-redundant-member-init)
    std::string_view username = {};
    std::string_view password = {};
    std::string_view domain = {};
    std::optional<std::uint16_t> port = {};
    std::string_view path = {};
    // NOLINTEND(readability-redundant-member-init)
};

constexpr auto kParseUrlCases = std::to_array<ParseUrlCase>({
    // RFC 3986:
    // > In general, a URI that uses the generic syntax for authority
    //   with an empty path should be normalized to a path of "/".
    // Do we want to normalize paths? Today an absent path stays absent.
    {
        .name = "scheme_only",
        .url = "scheme://",
        .scheme = "scheme",
    },
    {
        .name = "empty_authority_with_root_path",
        .url = "scheme:///",
        .scheme = "scheme",
        .path = "/",
    },
    {
        .name = "lowercase_scheme",
        .url = "lower://domain",
        .scheme = "lower",
        .domain = "domain",
    },
    {
        .name = "uppercase_scheme_is_lowercased",
        .url = "UPPER://domain:234/",
        .scheme = "upper",
        .domain = "domain",
        .port = 234,
        .path = "/",
    },
    {
        .name = "mixed_case_scheme_is_lowercased",
        .url = "Mixed://domain/path",
        .scheme = "mixed",
        .domain = "domain",
        .path = "/path",
    },
    {
        .name = "bracketed_ipv6_keeps_its_port",
        .url = "scheme://[::1]:123/path",
        .scheme = "scheme",
        .domain = "::1",
        .port = 123,
        .path = "/path",
    },
    {
        .name = "username_and_password_with_port",
        .url = "scheme://user:pass@domain:123/abc:321",
        .scheme = "scheme",
        .username = "user",
        .password = "pass",
        .domain = "domain",
        .port = 123,
        .path = "/abc:321",
    },
    {
        .name = "username_only_with_port",
        .url = "scheme://user@domain:123/abc:321",
        .scheme = "scheme",
        .username = "user",
        .domain = "domain",
        .port = 123,
        .path = "/abc:321",
    },
    {
        .name = "password_only_with_port",
        .url = "scheme://:pass@domain:123/abc:321",
        .scheme = "scheme",
        .password = "pass",
        .domain = "domain",
        .port = 123,
        .path = "/abc:321",
    },
    {
        .name = "no_credentials_with_port",
        .url = "scheme://domain:123/abc:321",
        .scheme = "scheme",
        .domain = "domain",
        .port = 123,
        .path = "/abc:321",
    },
    {
        .name = "username_and_password_without_port",
        .url = "scheme://user:pass@domain/abc:321",
        .scheme = "scheme",
        .username = "user",
        .password = "pass",
        .domain = "domain",
        .path = "/abc:321",
    },
    {
        .name = "username_only_without_port",
        .url = "scheme://user@domain/abc:321",
        .scheme = "scheme",
        .username = "user",
        .domain = "domain",
        .path = "/abc:321",
    },
    {
        .name = "password_only_without_port",
        .url = "scheme://:pass@domain/abc:321",
        .scheme = "scheme",
        .password = "pass",
        .domain = "domain",
        .path = "/abc:321",
    },
    {
        .name = "no_credentials_without_port",
        .url = "scheme://domain/abc:321",
        .scheme = "scheme",
        .domain = "domain",
        .path = "/abc:321",
    },
    {
        .name = "empty_authority_with_file_path",
        .url = "scheme:///path/to/file",
        .scheme = "scheme",
        .path = "/path/to/file",
    },
    // The '@' separating credentials from the domain is the first one, so a
    // later '@' belongs to the path.
    {
        .name = "at_sign_in_path_with_credentials",
        .url = "scheme://user:pass@domain/path/with/an@sign",
        .scheme = "scheme",
        .username = "user",
        .password = "pass",
        .domain = "domain",
        .path = "/path/with/an@sign",
    },
    {
        .name = "at_sign_in_path_without_credentials",
        .url = "scheme://domain/path/with/an@sign",
        .scheme = "scheme",
        .domain = "domain",
        .path = "/path/with/an@sign",
    },
    // A port with no domain in front of it is not recognised as a port at all;
    // the whole ":999" becomes the domain.
    {
        .name = "port_without_domain_is_taken_as_domain",
        .url = "scheme://:999/",
        .scheme = "scheme",
        .domain = ":999",
        .path = "/",
    },
    // An unbracketed IPv6 address is parsed as an address, not as host:port, so
    // the trailing ":1234" is folded into the address itself.
    {
        .name = "unbracketed_ipv6_absorbs_the_trailing_port",
        .url = "http://::1:1234/validators",
        .scheme = "http",
        .domain = "::0.1.18.52",
        .path = "/validators",
    },
});

class ParseUrlTest : public ::testing::TestWithParam<ParseUrlCase>
{
};

TEST_P(ParseUrlTest, splits_url_into_components)
{
    auto const& testCase = GetParam();

    ParsedUrl parsed;
    ASSERT_TRUE(parseUrl(parsed, std::string{testCase.url}));

    EXPECT_EQ(parsed.scheme, testCase.scheme);
    EXPECT_EQ(parsed.username, testCase.username);
    EXPECT_EQ(parsed.password, testCase.password);
    EXPECT_EQ(parsed.domain, testCase.domain);
    EXPECT_EQ(parsed.port, testCase.port);
    EXPECT_EQ(parsed.path, testCase.path);
}

INSTANTIATE_TEST_SUITE_P(
    StringUtilities,
    ParseUrlTest,
    ::testing::ValuesIn(kParseUrlCases),
    [](::testing::TestParamInfo<ParseUrlCase> const& info) {
        return std::string{info.param.name};
    });

struct ParseUrlFailureCase
{
    std::string_view name;
    std::string_view url;
};

constexpr auto kParseUrlFailureCases = std::to_array<ParseUrlFailureCase>({
    {.name = "empty", .url = ""},
    {.name = "no_scheme_separator", .url = "nonsense"},
    {.name = "empty_scheme", .url = "://"},
    {.name = "empty_scheme_with_path", .url = ":///"},
    {.name = "port_one_above_the_16_bit_range", .url = "scheme://user:pass@domain:65536/abc:321"},
    {.name = "port_far_above_the_16_bit_range", .url = "UPPER://domain:23498765/"},
    {.name = "port_zero", .url = "UPPER://domain:0/"},
    {.name = "port_with_a_plus_sign", .url = "UPPER://domain:+7/"},
    {.name = "negative_port", .url = "UPPER://domain:-7234/"},
    {.name = "port_of_punctuation", .url = "UPPER://domain:@#$56!/"},
});

class ParseUrlFailureTest : public ::testing::TestWithParam<ParseUrlFailureCase>
{
};

TEST_P(ParseUrlFailureTest, rejects_url)
{
    ParsedUrl parsed;
    EXPECT_FALSE(parseUrl(parsed, std::string{GetParam().url}));
}

INSTANTIATE_TEST_SUITE_P(
    StringUtilities,
    ParseUrlFailureTest,
    ::testing::ValuesIn(kParseUrlFailureCases),
    [](::testing::TestParamInfo<ParseUrlFailureCase> const& info) {
        return std::string{info.param.name};
    });

TEST_F(StringUtilitiesTest, parse_url_rejects_an_overlong_authority)
{
    ParsedUrl parsed;
    EXPECT_FALSE(parseUrl(parsed, std::format("s://{}", std::string(8192, ':'))));
}

namespace {

// A text and whether it has a login before its domain.
struct UrlHoldsLoginCase
{
    std::string_view url;
    bool holdsLogin;
};

constexpr auto kUrlHoldsLoginCases = std::to_array<test::Named<UrlHoldsLoginCase>>({
    {
        .value = {.url = "scheme://user:pass@domain/path", .holdsLogin = true},
        .name = "user_and_password",
    },
    {.value = {.url = "scheme://user@domain", .holdsLogin = true}, .name = "user_only"},
    {.value = {.url = "scheme://:pass@domain/", .holdsLogin = true}, .name = "password_only"},
    {.value = {.url = "scheme://@domain/", .holdsLogin = true}, .name = "empty_login"},
    {.value = {.url = " http://user:pass@domain:80/", .holdsLogin = true}, .name = "leading_space"},
    // parseUrl() refuses these two texts.
    {
        .value = {.url = "scheme://user:pass@domain:65536/", .holdsLogin = true},
        .name = "port_above_the_16_bit_range",
    },
    {.value = {.url = "//user@domain", .holdsLogin = true}, .name = "no_scheme_before_the_slashes"},
    {.value = {.url = "", .holdsLogin = false}, .name = "empty"},
    {.value = {.url = "nonsense", .holdsLogin = false}, .name = "no_scheme_separator"},
    {.value = {.url = "user@domain", .holdsLogin = false}, .name = "no_slashes"},
    {.value = {.url = "scheme:user@domain", .holdsLogin = false}, .name = "scheme_without_slashes"},
    {.value = {.url = "scheme://domain", .holdsLogin = false}, .name = "domain_only"},
    {.value = {.url = "scheme://domain:80/", .holdsLogin = false}, .name = "domain_and_port"},
    {
        .value = {.url = "scheme://domain/path/with/an@sign", .holdsLogin = false},
        .name = "at_sign_in_the_path",
    },
    {
        .value = {.url = "scheme://domain/user:pass@other//x@y", .holdsLogin = false},
        .name = "login_form_in_the_path",
    },
    {
        .value = {.url = "scheme:///user@domain", .holdsLogin = false},
        .name = "at_sign_after_an_empty_authority",
    },
    {
        .value = {.url = "scheme://domain?to=a@b", .holdsLogin = false},
        .name = "at_sign_in_the_query",
    },
    {
        .value = {.url = "scheme://domain#a@b", .holdsLogin = false},
        .name = "at_sign_in_the_fragment",
    },
    {
        .value = {.url = "scheme://user:pass@domain?to=a@b", .holdsLogin = true},
        .name = "login_before_a_query",
    },
    {
        .value = {.url = "scheme://user@domain#a", .holdsLogin = true},
        .name = "login_before_a_fragment",
    },
});

struct UrlHoldsLoginTest : ::testing::TestWithParam<test::Named<UrlHoldsLoginCase>>
{
};

}  // namespace

TEST_P(UrlHoldsLoginTest, url_holds_login_finds_an_at_sign_in_the_authority)
{
    auto const& testCase = GetParam().value;
    EXPECT_EQ(urlHoldsLogin(testCase.url), testCase.holdsLogin);
}

INSTANTIATE_TEST_SUITE_P(
    StringUtilities,
    UrlHoldsLoginTest,
    ::testing::ValuesIn(kUrlHoldsLoginCases),
    test::CaseName());

TEST_P(ParseUrlTest, url_holds_login_when_the_parsed_url_has_one)
{
    auto const& testCase = GetParam();
    EXPECT_EQ(
        urlHoldsLogin(testCase.url), !testCase.username.empty() || !testCase.password.empty());
}

TEST_F(StringUtilitiesTest, to_string)
{
    auto const result = to_string("hello");
    EXPECT_EQ(result, "hello");
}

TEST_F(StringUtilitiesTest, trim_whitespace)
{
    EXPECT_EQ(trimWhitespace(""), "");
    EXPECT_EQ(trimWhitespace("   "), "");
    EXPECT_EQ(trimWhitespace("abc"), "abc");
    EXPECT_EQ(trimWhitespace("  abc"), "abc");
    EXPECT_EQ(trimWhitespace("abc  "), "abc");
    EXPECT_EQ(trimWhitespace(" \t\n\v\f\r abc \t\n\v\f\r "), "abc");

    // Interior whitespace is preserved.
    EXPECT_EQ(trimWhitespace("  a b\tc  "), "a b\tc");
}

TEST_F(StringUtilitiesTest, to_lower)
{
    EXPECT_EQ(toLower(""), "");
    EXPECT_EQ(toLower("ABC"), "abc");
    EXPECT_EQ(toLower("AbC123"), "abc123");
    EXPECT_EQ(toLower("already lower"), "already lower");

    // Only 'A'-'Z' are remapped. Neighbouring punctuation and digits, which a
    // buggy range check could catch, must survive untouched.
    EXPECT_EQ(toLower("@[`{_^"), "@[`{_^");
}

// Both helpers are documented as depending only on their input. Guard that by
// checking the bytes just outside ASCII, which a locale-aware isspace/tolower
// could classify differently.
TEST_F(StringUtilitiesTest, trim_and_lower_ignore_locale)
{
    // 0xA0 is NO-BREAK SPACE in Latin-1 and is whitespace to some locales.
    std::string const nbsp("\xA0", 1);
    EXPECT_EQ(trimWhitespace(nbsp), nbsp);
    EXPECT_EQ(trimWhitespace(std::format(" {} ", nbsp)), nbsp);

    // 0xC0 is LATIN CAPITAL LETTER A WITH GRAVE in Latin-1.
    std::string const agrave("\xC0", 1);
    EXPECT_EQ(toLower(agrave), agrave);
}

}  // namespace xrpl
