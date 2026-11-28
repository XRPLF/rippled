#include <xrpl/json/Secret.h>

#include <xrpl/json/json_errors.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>
#include <helpers/Named.h>

#include <array>
#include <cstddef>
#include <format>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

using json::SecretOrigin;
using json::SecretPolicy;
using test::Named;

constexpr auto kMasked = "<masked>";
constexpr auto kSensitive = "sensitive";

constexpr auto kOrigins = std::to_array<Named<SecretOrigin>>({
    {.value = SecretOrigin::Reply, .name = "reply"},
    {.value = SecretOrigin::Request, .name = "request"},
});

constexpr auto kPolicies = std::to_array<Named<SecretPolicy>>({
    {.value = SecretPolicy::Mask, .name = "mask"},
    {.value = SecretPolicy::RevealReply, .name = "reveal_reply"},
    {.value = SecretPolicy::RevealAll, .name = "reveal_all"},
});

/**
 * The writers of JSON text.
 */
enum class Writer { Fast, Styled, StyledStream, Stream };

/**
 * The writers that take a policy.
 */
constexpr auto kPolicyWriters = std::to_array<Named<Writer>>({
    {.value = Writer::Fast, .name = "fast"},
    {.value = Writer::Styled, .name = "styled"},
});

/**
 * The writers that always mask.
 */
constexpr auto kMaskingWriters = std::to_array<Named<Writer>>({
    {.value = Writer::StyledStream, .name = "styled_stream"},
    {.value = Writer::Stream, .name = "stream"},
});

/**
 * Where a value is put in the document that a writer receives.
 */
enum class Place { Root, Member, Element, Deep };

constexpr auto kPlaces = std::to_array<Named<Place>>({
    {.value = Place::Root, .name = "root"},
    {.value = Place::Member, .name = "member"},
    {.value = Place::Element, .name = "element"},
    {.value = Place::Deep, .name = "deep"},
});

/**
 * Writes @p value with one of the writers.
 *
 * @param writer The writer to use.
 * @param value The value to write.
 * @param policy The policy of the writer. A writer that always masks does
 *        not read it.
 * @return The JSON text.
 */
[[nodiscard]] std::string
write(Writer writer, json::Value const& value, SecretPolicy policy)
{
    switch (writer)
    {
        case Writer::Fast:
            return json::FastWriter{policy}.write(value);

        case Writer::Styled:
            return json::StyledWriter{policy}.write(value);

        case Writer::StyledStream: {
            std::ostringstream out;
            json::StyledStreamWriter{}.write(out, value);
            return out.str();
        }

        case Writer::Stream: {
            std::string text;
            json::stream(value, [&text](void const* data, std::size_t n) {
                text.append(static_cast<char const*>(data), n);
            });
            return text;
        }
    }
    return {};
}

/**
 * Builds a request whose member `secret` is a secret.
 *
 * @param origin The origin that the secret gets.
 * @param secret The value of the member `secret`.
 * @return The request, with its secret members marked.
 */
[[nodiscard]] json::Value
markedRequest(SecretOrigin origin, json::Value const& secret = kSensitive)
{
    json::Value request(json::ValueType::Object);
    request[jss::secret] = secret;
    json::markSecretMembers(request, origin);
    return request;
}

/**
 * Returns a copy of @p value that is a secret.
 *
 * @param value The value to mark.
 * @param origin The origin that the copy gets.
 * @return The marked copy.
 */
[[nodiscard]] json::Value
marked(json::Value const& value, SecretOrigin origin)
{
    return markedRequest(origin, value)[jss::secret];
}

/**
 * Move-constructs a value. The caller reads @p source after the call.
 *
 * @param source The value to move from.
 * @return The value that took the content of @p source.
 */
[[nodiscard]] json::Value
moveFrom(json::Value& source)
{
    return json::Value{std::move(source)};
}

/**
 * Move-assigns a value. The caller reads @p source after the call.
 *
 * @param target The value to assign to.
 * @param source The value to move from.
 */
void
moveInto(json::Value& target, json::Value& source)
{
    target = std::move(source);
}

/**
 * Builds a `sign` request in the form of the JSON-RPC transport.
 *
 * @param param The first element of `params`.
 * @return The request.
 */
[[nodiscard]] json::Value
signRequest(json::Value const& param)
{
    json::Value request(json::ValueType::Object);
    request[jss::method] = "sign";
    request[jss::params] = json::ValueType::Array;
    request[jss::params][0u] = param;
    return request;
}

/**
 * Builds a document that holds @p value at @p place.
 *
 * @param place Where the value goes.
 * @param value The value to put there.
 * @return The document.
 */
[[nodiscard]] json::Value
documentWith(Place place, json::Value const& value)
{
    switch (place)
    {
        case Place::Root:
            return value;

        case Place::Member: {
            json::Value object(json::ValueType::Object);
            object[jss::account] = "rSomeAccount";
            object[jss::secret] = value;
            return object;
        }

        case Place::Element: {
            json::Value array(json::ValueType::Array);
            array.append(value);
            array.append(1);
            return array;
        }

        case Place::Deep:
            return signRequest(documentWith(Place::Member, value));
    }
    return {};
}

/**
 * Returns one value of each JSON type with the name of the type.
 *
 * @return The values.
 */
[[nodiscard]] std::vector<Named<json::Value>>
valueOfEachType()
{
    json::Value array(json::ValueType::Array);
    array.append(kSensitive);
    array.append(2);

    json::Value object(json::ValueType::Object);
    object[jss::account] = kSensitive;

    return {
        {.value = json::Value{kSensitive}, .name = "string"},
        {.value = json::Value{12345}, .name = "int"},
        {.value = json::Value{7u}, .name = "uint"},
        {.value = json::Value{1.5}, .name = "real"},
        {.value = json::Value{true}, .name = "bool"},
        {.value = json::Value{json::ValueType::Null}, .name = "null"},
        {.value = array, .name = "array"},
        {.value = object, .name = "object"},
    };
}

/**
 * A case of the writer matrix: a writer, the origin and the content of a
 * secret, the policy of the writer and the place of the secret.
 */
using WriterCase = std::tuple<
    Named<Writer>,
    Named<SecretOrigin>,
    Named<json::Value>,
    Named<SecretPolicy>,
    Named<Place>>;

struct SecretWriterTest : ::testing::TestWithParam<WriterCase>
{
};

}  // namespace

TEST_P(SecretWriterTest, masks_a_secret_by_its_policy)
{
    auto const& [writer, origin, content, policy, place] = GetParam();
    json::Value const mask{kMasked};
    auto const secret = marked(content.value, origin.value);
    auto const masked = origin.value == SecretOrigin::Request
        ? policy.value != SecretPolicy::RevealAll
        : policy.value == SecretPolicy::Mask;

    // A masked value is written as the mask string in its place. A revealed value is written as
    // a value with no mark.
    auto const expected = write(
        writer.value, documentWith(place.value, masked ? mask : content.value), SecretPolicy::Mask);
    EXPECT_EQ(write(writer.value, documentWith(place.value, secret), policy.value), expected);
}

INSTANTIATE_TEST_SUITE_P(
    PolicyWriters,
    SecretWriterTest,
    ::testing::Combine(
        ::testing::ValuesIn(kPolicyWriters),
        ::testing::ValuesIn(kOrigins),
        ::testing::ValuesIn(valueOfEachType()),
        ::testing::ValuesIn(kPolicies),
        ::testing::ValuesIn(kPlaces)),
    test::CaseName());

// A writer that always masks does not read its policy, so it gets one.
INSTANTIATE_TEST_SUITE_P(
    MaskingWriters,
    SecretWriterTest,
    ::testing::Combine(
        ::testing::ValuesIn(kMaskingWriters),
        ::testing::ValuesIn(kOrigins),
        ::testing::ValuesIn(valueOfEachType()),
        ::testing::Values(kPolicies.front()),
        ::testing::ValuesIn(kPlaces)),
    test::CaseName());

namespace {

struct SecretOriginTest : ::testing::TestWithParam<Named<SecretOrigin>>
{
    /**
     * The origin of the case.
     */
    SecretOrigin const origin = GetParam().value;
};

}  // namespace

INSTANTIATE_TEST_SUITE_P(Secret, SecretOriginTest, ::testing::ValuesIn(kOrigins), test::CaseName());

TEST_P(SecretOriginTest, writers_without_a_policy_mask)
{
    auto const document = documentWith(Place::Deep, marked(json::Value{kSensitive}, origin));
    auto const compact = write(Writer::Fast, document, SecretPolicy::Mask);
    auto const styled = write(Writer::Styled, document, SecretPolicy::Mask);

    EXPECT_FALSE(compact.contains(kSensitive));
    EXPECT_TRUE(compact.contains(kMasked));
    EXPECT_FALSE(styled.contains(kSensitive));
    EXPECT_TRUE(styled.contains(kMasked));

    EXPECT_EQ(to_string(document), compact);
    EXPECT_EQ(json::FastWriter{}.write(document), compact);
    EXPECT_EQ(pretty(document), styled);
    EXPECT_EQ(document.toStyledString(), styled);
    EXPECT_EQ(json::StyledWriter{}.write(document), styled);

    std::ostringstream streamed;
    streamed << document;
    EXPECT_FALSE(streamed.str().contains(kSensitive));
    EXPECT_TRUE(streamed.str().contains(kMasked));
    EXPECT_EQ(streamed.str(), write(Writer::StyledStream, document, SecretPolicy::Mask));

    std::ostringstream compacted;
    compacted << json::Compact{json::Value{document}};
    EXPECT_EQ(compacted.str(), compact);

    EXPECT_EQ(write(Writer::Stream, document, SecretPolicy::Mask), std::format("{}\n", compact));
}

TEST(Secret, origin_that_is_no_enumerator_is_masked_under_every_policy)
{
    // The mark of a value has room for one origin more than SecretOrigin names.
    auto const origin = static_cast<SecretOrigin>(3);
    auto const secret = marked(json::Value{kSensitive}, origin);
    ASSERT_EQ(secret.secretOrigin(), origin);

    json::Value const mask{kMasked};
    for (auto const& policy : kPolicies)
    {
        EXPECT_TRUE(json::detail::isMasked(secret, policy.value)) << policy.name;
        for (auto const& place : kPlaces)
        {
            auto const document = documentWith(place.value, secret);
            auto const expected = documentWith(place.value, mask);
            for (auto const& writer : kPolicyWriters)
            {
                EXPECT_EQ(
                    write(writer.value, document, policy.value),
                    write(writer.value, expected, SecretPolicy::Mask))
                    << writer.name << ' ' << policy.name << ' ' << place.name;
            }
        }
    }

    // A writer that always masks reads no policy.
    for (auto const& place : kPlaces)
    {
        auto const document = documentWith(place.value, secret);
        auto const expected = documentWith(place.value, mask);
        for (auto const& writer : kMaskingWriters)
        {
            EXPECT_EQ(
                write(writer.value, document, SecretPolicy::Mask),
                write(writer.value, expected, SecretPolicy::Mask))
                << writer.name << ' ' << place.name;
        }
    }
}

TEST(Secret, quoted_secret_mask_is_the_mask_as_a_json_string)
{
    EXPECT_EQ(json::detail::kQuotedSecretMask, json::valueToQuotedString(kMasked));
    EXPECT_EQ(json::detail::kQuotedSecretMask, to_string(json::Value{json::kSecretMask}));
}

TEST(Secret, masked_request_has_the_bytes_of_a_request_with_the_mask_in_place)
{
    auto request = signRequest(documentWith(Place::Member, kSensitive));
    request[jss::params][0u][jss::tx_json][jss::Account] = "rSomeAccount";
    request[jss::params][0u][jss::tx_json][jss::seed] = json::ValueType::Array;
    request[jss::params][0u][jss::tx_json][jss::seed].append(1);
    request[jss::params][0u][jss::tx_json][jss::seed].append(2);

    json::markSecretMembers(request, SecretOrigin::Request);

    EXPECT_EQ(
        to_string(request),
        R"({"method":"sign","params":[{"account":"rSomeAccount","secret":"<masked>",)"
        R"("tx_json":{"Account":"rSomeAccount","seed":"<masked>"}}]})");
    EXPECT_EQ(to_string(request, SecretPolicy::RevealReply), to_string(request));
    EXPECT_EQ(
        to_string(request, SecretPolicy::RevealAll),
        R"({"method":"sign","params":[{"account":"rSomeAccount","secret":"sensitive",)"
        R"("tx_json":{"Account":"rSomeAccount","seed":[1,2]}}]})");
}

TEST_P(SecretOriginTest, copy_has_the_origin_of_its_source)
{
    auto const source = marked(json::Value{kSensitive}, origin);
    ASSERT_TRUE(source.isSecret());
    ASSERT_EQ(source.secretOrigin(), origin);

    json::Value const copy{source};
    EXPECT_EQ(copy.secretOrigin(), origin);
    EXPECT_EQ(copy, kSensitive);

    // The source keeps its origin.
    EXPECT_EQ(source.secretOrigin(), origin);

    json::Value assigned{"other"};
    assigned = source;
    EXPECT_EQ(assigned.secretOrigin(), origin);
    EXPECT_EQ(assigned, kSensitive);
}

TEST_P(SecretOriginTest, move_takes_the_origin_and_clears_it_in_the_source)
{
    auto source = marked(json::Value{kSensitive}, origin);

    auto const moved = moveFrom(source);
    EXPECT_EQ(moved.secretOrigin(), origin);
    EXPECT_EQ(moved, kSensitive);
    EXPECT_EQ(source.secretOrigin(), SecretOrigin::None);
    EXPECT_TRUE(source.isNull());

    auto second = marked(json::Value{kSensitive}, origin);
    json::Value assigned{"other"};
    moveInto(assigned, second);
    EXPECT_EQ(assigned.secretOrigin(), origin);
    EXPECT_EQ(assigned, kSensitive);
    EXPECT_EQ(second.secretOrigin(), SecretOrigin::None);
}

TEST(Secret, swap_exchanges_the_origins)
{
    auto fromRequest = marked(json::Value{kSensitive}, SecretOrigin::Request);
    json::Value plain{"plain"};

    fromRequest.swap(plain);
    EXPECT_EQ(fromRequest.secretOrigin(), SecretOrigin::None);
    EXPECT_EQ(fromRequest, "plain");
    EXPECT_EQ(plain.secretOrigin(), SecretOrigin::Request);
    EXPECT_EQ(plain, kSensitive);

    auto fromReply = marked(json::Value{kSensitive}, SecretOrigin::Reply);
    fromReply.swap(plain);
    EXPECT_EQ(fromReply.secretOrigin(), SecretOrigin::Request);
    EXPECT_EQ(plain.secretOrigin(), SecretOrigin::Reply);
}

TEST_P(SecretOriginTest, plain_value_assigned_to_a_secret_member_is_not_a_secret)
{
    auto request = markedRequest(origin);
    ASSERT_EQ(request[jss::secret].secretOrigin(), origin);

    request[jss::secret] = "replacement";
    EXPECT_FALSE(request[jss::secret].isSecret());
    EXPECT_TRUE(to_string(request).contains("replacement"));
}

TEST_P(SecretOriginTest, secret_assigned_to_a_plain_member_keeps_its_origin)
{
    auto request = markedRequest(origin);
    request[jss::account] = "rSomeAccount";

    // A member with another name, an array element and a removed member all hold the value.
    json::Value echo(json::ValueType::Object);
    echo[jss::id] = request[jss::secret];
    echo[jss::request] = request;
    echo[jss::params].append(request[jss::secret]);
    EXPECT_EQ(echo[jss::id].secretOrigin(), origin);
    EXPECT_EQ(echo[jss::request][jss::secret].secretOrigin(), origin);
    EXPECT_EQ(echo[jss::params][0u].secretOrigin(), origin);
    EXPECT_FALSE(to_string(echo).contains(kSensitive));

    auto const removed = request.removeMember(jss::secret);
    EXPECT_EQ(removed.secretOrigin(), origin);
    EXPECT_EQ(removed, kSensitive);
    EXPECT_EQ(to_string(removed), json::detail::kQuotedSecretMask);

    // A value built from the text of a secret is a new value, so it is not a secret.
    json::Value const rebuilt{removed.asSecretString()};
    EXPECT_FALSE(rebuilt.isSecret());
}

namespace {

struct SecretValueTest : ::testing::TestWithParam<Named<json::Value>>
{
};

}  // namespace

TEST_P(SecretValueTest, comparison_ignores_the_origin)
{
    auto const& value = GetParam().value;
    auto const fromRequest = marked(value, SecretOrigin::Request);
    auto const fromReply = marked(value, SecretOrigin::Reply);

    EXPECT_TRUE(fromRequest == value);
    EXPECT_TRUE(value == fromRequest);
    EXPECT_TRUE(fromReply == fromRequest);
    EXPECT_FALSE(fromRequest != value);
    EXPECT_FALSE(fromRequest < value);
    EXPECT_FALSE(value < fromRequest);
    EXPECT_TRUE(fromRequest <= value);
    EXPECT_TRUE(fromRequest >= value);
    EXPECT_FALSE(fromRequest > value);
}

INSTANTIATE_TEST_SUITE_P(
    Secret,
    SecretValueTest,
    ::testing::ValuesIn(valueOfEachType()),
    test::CaseName());

TEST_P(SecretOriginTest, comparison_with_text_ignores_the_origin)
{
    EXPECT_TRUE(marked(json::Value{kSensitive}, origin) == kSensitive);
}

TEST_P(SecretOriginTest, every_secret_field_is_marked)
{
    json::Value request(json::ValueType::Object);
    for (auto const field : json::kSecretFields)
        request[std::string{field}] = kSensitive;
    EXPECT_FALSE(json::secretMembersHaveOrigin(request, SecretOrigin::Request));

    json::markSecretMembers(request, origin);
    EXPECT_EQ(
        json::secretMembersHaveOrigin(request, SecretOrigin::Request),
        origin == SecretOrigin::Request);
    EXPECT_FALSE(request.isSecret());
    for (auto const field : json::kSecretFields)
    {
        auto const& member = request[std::string{field}];
        EXPECT_EQ(member.secretOrigin(), origin) << field;

        // The mark leaves the value in place for the handler that reads it.
        EXPECT_EQ(member, kSensitive) << field;
    }

    EXPECT_FALSE(to_string(request).contains(kSensitive));
    EXPECT_EQ(
        to_string(request, SecretPolicy::RevealReply).contains(kSensitive),
        origin == SecretOrigin::Reply);
    EXPECT_TRUE(to_string(request, SecretPolicy::RevealAll).contains(kSensitive));
}

TEST(Secret, names_are_matched_exactly)
{
    static constexpr std::array kNames{"secrets", "Secret", "my_secret", "seedling", "sec", ""};

    json::Value request(json::ValueType::Object);
    for (auto const* name : kNames)
        request[name] = kSensitive;
    auto const before = to_string(request);

    EXPECT_TRUE(json::secretMembersHaveOrigin(request, SecretOrigin::Request));
    json::markSecretMembers(request, SecretOrigin::Request);
    for (auto const* name : kNames)
        EXPECT_FALSE(request[name].isSecret()) << name;
    EXPECT_EQ(to_string(request), before);
}

TEST(Secret, nested_secret_is_marked_at_any_depth)
{
    // Where the JSON-RPC transport carries a secret: inside `params`.
    auto request = signRequest(documentWith(Place::Member, kSensitive));

    EXPECT_FALSE(json::secretMembersHaveOrigin(request, SecretOrigin::Request));
    json::markSecretMembers(request, SecretOrigin::Request);
    EXPECT_TRUE(json::secretMembersHaveOrigin(request, SecretOrigin::Request));
    EXPECT_EQ(request[jss::params][0u][jss::secret].secretOrigin(), SecretOrigin::Request);
    EXPECT_FALSE(request[jss::params][0u][jss::account].isSecret());
    EXPECT_FALSE(request[jss::params].isSecret());
    EXPECT_FALSE(request[jss::params][0u].isSecret());

    // A secret in an array element, which names no member of its own.
    json::Value array(json::ValueType::Array);
    array[0u][jss::passphrase] = kSensitive;
    array[1u] = kSensitive;

    json::markSecretMembers(array, SecretOrigin::Request);
    EXPECT_EQ(array[0u][jss::passphrase].secretOrigin(), SecretOrigin::Request);
    EXPECT_FALSE(array[0u].isSecret());
    EXPECT_FALSE(array[1u].isSecret());

    // A secret under as many levels as the nesting limit of the parser.
    json::Value nested(json::ValueType::Object);
    nested[jss::secret] = kSensitive;
    for (auto i = 0u; i < json::Reader::kNestLimit; ++i)
    {
        json::Value outer(json::ValueType::Object);
        outer[jss::params] = nested;
        nested = outer;
    }

    json::markSecretMembers(nested, SecretOrigin::Request);
    EXPECT_TRUE(json::secretMembersHaveOrigin(nested, SecretOrigin::Request));
    auto const* level = &nested;
    for (auto i = 0u; i < json::Reader::kNestLimit; ++i)
        level = &(*level)[jss::params];
    EXPECT_EQ((*level)[jss::secret].secretOrigin(), SecretOrigin::Request);
    EXPECT_FALSE(to_string(nested).contains(kSensitive));
}

TEST(Secret, secret_holding_a_container_is_replaced_whole)
{
    json::Value request(json::ValueType::Object);
    request[jss::secret] = json::ValueType::Object;
    request[jss::secret][jss::seed] = kSensitive;
    request[jss::seed] = json::ValueType::Array;
    request[jss::seed][0u] = kSensitive;

    json::markSecretMembers(request, SecretOrigin::Request);
    EXPECT_EQ(request[jss::secret].secretOrigin(), SecretOrigin::Request);
    EXPECT_EQ(request[jss::seed].secretOrigin(), SecretOrigin::Request);

    // The walk stops at a secret, because a writer replaces it whole.
    EXPECT_FALSE(request[jss::secret][jss::seed].isSecret());
    EXPECT_TRUE(json::secretMembersHaveOrigin(request, SecretOrigin::Request));

    EXPECT_EQ(to_string(request), R"({"secret":"<masked>","seed":"<masked>"})");
    EXPECT_EQ(pretty(request), "{\n   \"secret\" : \"<masked>\",\n   \"seed\" : \"<masked>\"\n}\n");
}

TEST_P(SecretValueTest, value_without_secret_members_is_left_alone)
{
    auto const& value = GetParam().value;
    auto copy = value;
    json::markSecretMembers(copy, SecretOrigin::Request);
    EXPECT_FALSE(copy.isSecret());
    EXPECT_EQ(to_string(copy), to_string(value));
    EXPECT_TRUE(json::secretMembersHaveOrigin(value, SecretOrigin::Request));
}

TEST(Secret, container_without_members_is_left_alone)
{
    json::Value object(json::ValueType::Object);
    json::markSecretMembers(object, SecretOrigin::Request);
    EXPECT_EQ(to_string(object), "{}");

    json::Value array(json::ValueType::Array);
    json::markSecretMembers(array, SecretOrigin::Request);
    EXPECT_EQ(to_string(array), "[]");
}

TEST(Secret, generated_secret_is_revealed_to_the_client_only)
{
    auto const direct = json::Value::secret(kSensitive);
    EXPECT_TRUE(direct.isString());
    EXPECT_EQ(direct.secretOrigin(), SecretOrigin::Reply);
    EXPECT_EQ(direct, kSensitive);
    EXPECT_EQ(direct.asString(), kSensitive);

    json::Value reply(json::ValueType::Object);
    reply[jss::master_seed] = json::Value::secret(kSensitive);
    reply[jss::account_id] = "rSomeAccount";

    EXPECT_EQ(reply[jss::master_seed].secretOrigin(), SecretOrigin::Reply);
    EXPECT_EQ(to_string(reply), R"({"account_id":"rSomeAccount","master_seed":"<masked>"})");
    EXPECT_EQ(
        to_string(reply, SecretPolicy::RevealReply),
        R"({"account_id":"rSomeAccount","master_seed":"sensitive"})");
    EXPECT_EQ(
        to_string(reply, SecretPolicy::RevealAll),
        R"({"account_id":"rSomeAccount","master_seed":"sensitive"})");

    // The copy of a request inside the same reply keeps its secret masked.
    reply[jss::request] = markedRequest(SecretOrigin::Request);
    EXPECT_EQ(
        to_string(reply, SecretPolicy::RevealReply),
        R"({"account_id":"rSomeAccount","master_seed":"sensitive",)"
        R"("request":{"secret":"<masked>"}})");
}

namespace {

struct SecretAccessorTest : ::testing::Test
{
    /**
     * A request whose member `secret` is a secret of the request.
     */
    json::Value request = markedRequest(SecretOrigin::Request);
};

}  // namespace

TEST_F(SecretAccessorTest, plain_accessor_throws_for_a_request_secret)
{
    request[jss::account] = "rSomeAccount";
    auto const& secret = request[jss::secret];

    EXPECT_THROW((void)secret.asCString(), json::Error);

    // The message of the error does not hold the value.
    try
    {
        (void)secret.asString();
        FAIL() << "asString returned";
    }
    catch (json::Error const& e)
    {
        EXPECT_FALSE(std::string_view{e.what()}.contains(kSensitive));
    }

    // The plain accessors read a member that is not a secret.
    EXPECT_EQ(request[jss::account].asString(), "rSomeAccount");
    EXPECT_STREQ(request[jss::account].asCString(), "rSomeAccount");
}

TEST_F(SecretAccessorTest, secret_accessor_reads_each_value)
{
    EXPECT_EQ(request[jss::secret].asSecretString(), kSensitive);
    EXPECT_STREQ(request[jss::secret].asSecretCString(), kSensitive);

    // A secret of a reply is read by each accessor.
    auto const generated = json::Value::secret(kSensitive);
    EXPECT_EQ(generated.asSecretString(), kSensitive);
    EXPECT_EQ(generated.asString(), kSensitive);
    EXPECT_STREQ(generated.asCString(), kSensitive);

    json::Value reply(json::ValueType::Object);
    reply[jss::master_seed] = kSensitive;
    json::markSecretMembers(reply, SecretOrigin::Reply);
    EXPECT_EQ(reply[jss::master_seed].asString(), kSensitive);

    // A value that is not a secret.
    json::Value const plain{"text"};
    EXPECT_EQ(plain.asSecretString(), "text");
    EXPECT_STREQ(plain.asSecretCString(), "text");
    EXPECT_EQ(json::Value{7}.asSecretString(), "7");
}

TEST_F(SecretAccessorTest, comparison_and_writers_read_a_request_secret)
{
    auto const& secret = request[jss::secret];

    // The comparisons read the text and ignore the origin.
    EXPECT_FALSE(secret == "other");
    EXPECT_TRUE(secret == json::Value{kSensitive});
    EXPECT_FALSE(secret < json::Value{kSensitive});
    EXPECT_TRUE(static_cast<bool>(secret));

    // Each writer reads the value. The policy selects what it writes.
    EXPECT_EQ(to_string(request), R"({"secret":"<masked>"})");
    EXPECT_EQ(
        to_string(request, SecretPolicy::RevealAll),
        std::format(R"({{"secret":"{}"}})", kSensitive));
}

}  // namespace xrpl
