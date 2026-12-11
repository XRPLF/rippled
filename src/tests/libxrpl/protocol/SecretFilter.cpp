#include <xrpl/protocol/SecretFilter.h>

#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

constexpr std::string_view kSensitive = "sensitive";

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
 * Builds an object that has an account and a member `secret`.
 *
 * @param secret The value of the member `secret`.
 * @return The object.
 */
[[nodiscard]] json::Value
objectWithSecret(json::Value const& secret)
{
    json::Value object(json::ValueType::Object);
    object[jss::account] = "rSomeAccount";
    object[jss::secret] = secret;
    return object;
}

/**
 * Returns one value of each JSON type. Each container holds kSensitive.
 *
 * @return The values.
 */
[[nodiscard]] std::vector<json::Value>
valueOfEachType()
{
    json::Value array(json::ValueType::Array);
    array.append(kSensitive);
    array.append(2);

    json::Value object(json::ValueType::Object);
    object[jss::account] = kSensitive;

    return {
        json::Value{kSensitive},
        json::Value{12345},
        json::Value{7u},
        json::Value{1.5},
        json::Value{true},
        json::Value{json::ValueType::Null},
        array,
        object,
    };
}

}  // namespace

TEST(SecretFilter, list_has_each_secret_field_one_time)
{
    // The names are literals here, so a changed jss entry fails the test.
    static constexpr auto kExpected = std::to_array<std::string_view>({
        "admin_password",
        "admin_user",
        "master_key",
        "master_seed",
        "master_seed_hex",
        "passphrase",
        "password",
        "secret",
        "seed",
        "seed_hex",
        "url",
        "url_password",
        "url_username",
        "username",
        "validation_key",
        "validation_private_key",
        "validation_seed",
    });

    EXPECT_TRUE(std::ranges::equal(rpc::kSecretFields, kExpected));
    EXPECT_TRUE(std::ranges::is_sorted(rpc::kSecretFields));
    EXPECT_EQ(std::ranges::adjacent_find(rpc::kSecretFields), rpc::kSecretFields.end());
}

TEST(SecretFilter, every_secret_field_is_masked)
{
    json::Value request(json::ValueType::Object);
    for (auto const field : rpc::kSecretFields)
    {
        EXPECT_TRUE(rpc::isSecretField(field)) << field;
        request[std::string{field}] = kSensitive;
    }
    request[jss::account] = "rSomeAccount";

    auto const filtered = rpc::maskSecrets(request);
    for (auto const field : rpc::kSecretFields)
    {
        std::string const name{field};
        EXPECT_EQ(filtered[name], rpc::kSecretMask) << field;

        // The source keeps the value for the handler that reads it.
        EXPECT_EQ(request[name], kSensitive) << field;
    }
    EXPECT_EQ(filtered[jss::account], "rSomeAccount");
    EXPECT_EQ(filtered.size(), request.size());
    EXPECT_FALSE(to_string(filtered).contains(kSensitive));
}

TEST(SecretFilter, mask_is_a_json_string_in_the_output_of_each_writer)
{
    EXPECT_EQ(rpc::kSecretMask, "<masked>");

    auto const filtered = rpc::maskSecrets(objectWithSecret(12345));
    EXPECT_TRUE(filtered[jss::secret].isString());

    EXPECT_EQ(to_string(filtered), R"({"account":"rSomeAccount","secret":"<masked>"})");
    EXPECT_EQ(
        pretty(filtered),
        "{\n   \"account\" : \"rSomeAccount\",\n   \"secret\" : \"<masked>\"\n}\n");

    std::ostringstream compact;
    compact << json::Compact{json::Value{filtered}};
    EXPECT_EQ(compact.str(), to_string(filtered));

    std::ostringstream styled;
    styled << filtered;
    EXPECT_TRUE(styled.str().contains(R"("secret" : "<masked>")"));
}

TEST(SecretFilter, filtered_request_has_the_bytes_of_the_request_with_the_mask_in_place)
{
    auto request = signRequest(objectWithSecret(kSensitive));
    request[jss::params][0u][jss::tx_json][jss::Account] = "rSomeAccount";
    request[jss::params][0u][jss::tx_json][jss::seed] = json::ValueType::Array;
    request[jss::params][0u][jss::tx_json][jss::seed].append(1);
    request[jss::params][0u][jss::tx_json][jss::seed].append(2);

    EXPECT_EQ(
        to_string(rpc::maskSecrets(request)),
        R"({"method":"sign","params":[{"account":"rSomeAccount","secret":"<masked>",)"
        R"("tx_json":{"Account":"rSomeAccount","seed":"<masked>"}}]})");
    EXPECT_EQ(
        to_string(request),
        R"({"method":"sign","params":[{"account":"rSomeAccount","secret":"sensitive",)"
        R"("tx_json":{"Account":"rSomeAccount","seed":[1,2]}}]})");
}

TEST(SecretFilter, names_are_matched_exactly)
{
    static constexpr auto kNames = std::to_array<std::string_view>({
        "secrets",
        "Secret",
        "my_secret",
        "seedling",
        "sec",
        "",
    });

    json::Value request(json::ValueType::Object);
    for (auto const name : kNames)
    {
        EXPECT_FALSE(rpc::isSecretField(name)) << name;
        request[std::string{name}] = kSensitive;
    }

    EXPECT_EQ(rpc::maskSecrets(request), request);
}

TEST(SecretFilter, nested_secret_is_masked_at_any_depth)
{
    // Where the JSON-RPC transport carries a secret: inside `params`.
    auto request = signRequest(objectWithSecret(kSensitive));
    request = rpc::maskSecrets(std::move(request));
    EXPECT_EQ(request[jss::params][0u][jss::secret], rpc::kSecretMask);
    EXPECT_EQ(request[jss::params][0u][jss::account], "rSomeAccount");
    EXPECT_EQ(request[jss::method], "sign");

    // A secret in an array element, which names no member of its own.
    json::Value array(json::ValueType::Array);
    array[0u][jss::passphrase] = kSensitive;
    array[1u] = kSensitive;
    array = rpc::maskSecrets(std::move(array));
    EXPECT_EQ(array[0u][jss::passphrase], rpc::kSecretMask);
    EXPECT_EQ(array[1u], kSensitive);

    // A secret under as many levels as the nesting limit of the parser.
    json::Value nested(json::ValueType::Object);
    nested[jss::secret] = kSensitive;
    for (auto i = 0u; i < json::Reader::kNestLimit; ++i)
    {
        json::Value outer(json::ValueType::Object);
        outer[jss::params] = nested;
        nested = outer;
    }
    nested = rpc::maskSecrets(std::move(nested));
    auto const* level = &std::as_const(nested);
    for (auto i = 0u; i < json::Reader::kNestLimit; ++i)
        level = &(*level)[jss::params];
    EXPECT_EQ((*level)[jss::secret], rpc::kSecretMask);
    EXPECT_FALSE(to_string(nested).contains(kSensitive));
}

TEST(SecretFilter, secret_of_each_type_is_replaced_whole)
{
    for (auto const& secret : valueOfEachType())
    {
        auto const filtered = rpc::maskSecrets(signRequest(objectWithSecret(secret)));
        EXPECT_EQ(filtered[jss::params][0u][jss::secret], rpc::kSecretMask) << to_string(secret);
        EXPECT_FALSE(to_string(filtered).contains(kSensitive)) << to_string(secret);
    }

    // A secret field inside a secret goes away with the member that holds it.
    json::Value request(json::ValueType::Object);
    request[jss::secret] = json::ValueType::Object;
    request[jss::secret][jss::seed] = kSensitive;
    request[jss::seed] = json::ValueType::Array;
    request[jss::seed][0u] = kSensitive;
    EXPECT_EQ(to_string(rpc::maskSecrets(request)), R"({"secret":"<masked>","seed":"<masked>"})");
}

TEST(SecretFilter, value_without_secret_members_is_left_alone)
{
    // The filtered value has no name, so a secret name does not apply to it.
    for (auto const& value : valueOfEachType())
        EXPECT_EQ(rpc::maskSecrets(value), value) << to_string(value);

    EXPECT_EQ(to_string(rpc::maskSecrets(json::Value{json::ValueType::Object})), "{}");
    EXPECT_EQ(to_string(rpc::maskSecrets(json::Value{json::ValueType::Array})), "[]");
}

TEST(SecretFilter, copy_and_rvalue_give_the_same_value)
{
    auto const request = signRequest(objectWithSecret(kSensitive));
    auto const before = to_string(request);

    auto const copied = rpc::maskSecrets(request);
    EXPECT_EQ(to_string(request), before);
    EXPECT_NE(copied, request);

    auto moved = request;
    EXPECT_EQ(rpc::maskSecrets(std::move(moved)), copied);

    // A second pass changes nothing.
    EXPECT_EQ(rpc::maskSecrets(copied), copied);
}

TEST(SecretFilter, generated_secret_is_shown_and_the_echoed_request_is_masked)
{
    // The reply of `wallet_propose` goes to its client with no filter. The request is filtered
    // where it is copied into the reply.
    json::Value reply(json::ValueType::Object);
    reply[jss::master_seed] = kSensitive;
    reply[jss::account_id] = "rSomeAccount";
    reply[jss::request] = rpc::maskSecrets(objectWithSecret("typed"));

    EXPECT_EQ(
        to_string(reply),
        R"({"account_id":"rSomeAccount","master_seed":"sensitive",)"
        R"("request":{"account":"rSomeAccount","secret":"<masked>"}})");

    // A log line filters the whole reply.
    EXPECT_EQ(
        to_string(rpc::maskSecrets(reply)),
        R"({"account_id":"rSomeAccount","master_seed":"<masked>",)"
        R"("request":{"account":"rSomeAccount","secret":"<masked>"}})");
}
