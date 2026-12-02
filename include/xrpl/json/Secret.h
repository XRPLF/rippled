#pragma once

#include <array>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

namespace json {

class Value;

/**
 * Names of the fields that carry a secret, in a request or in a reply.
 *
 * markSecretMembers() marks a member by its name alone, so it also marks a
 * member that has one of these names and is not a secret. `master_key` is a
 * seed in the `wallet_propose` reply and a public key in the `manifest` and
 * `validator_info` replies and in the `manifests` and `validations`
 * streams. `username` is a credential of a `subscribe` request and the name
 * of the caller in the `ping` reply. `url` is the address of a `subscribe`
 * request, which can hold a login, as in
 * `scheme://username:password@hostname/`. A name cannot tell them apart,
 * and to mask a public value costs less than to show a secret.
 *
 * The names are literals, because jss.h is in a module above this one.
 * jss.h checks each literal against its jss entry at compile time.
 */
inline constexpr auto kSecretFields = std::to_array<std::string_view>({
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

namespace detail {

/**
 * The bytes that a JSON writer puts into its output in place of a secret:
 * kSecretMask in double quotes, which is a JSON string.
 */
inline constexpr std::string_view kQuotedSecretMask{R"("<masked>")"};

}  // namespace detail

/**
 * The string value that a secret has in JSON output. A reader that parses
 * the output gets this text as the value of each masked member.
 */
inline constexpr std::string_view kSecretMask =
    detail::kQuotedSecretMask.substr(1, detail::kQuotedSecretMask.size() - 2);

/**
 * The message that a secret belongs to, which decides who can read it.
 */
enum class SecretOrigin : unsigned char {
    /**
     * The value is not a secret.
     */
    None,

    /**
     * The server made it for a reply. The client that receives the reply can
     * read it.
     */
    Reply,

    /**
     * It arrived in a request. No reply and no log line shows it, also where
     * a reply echoes the request.
     */
    Request,
};

namespace detail {

/**
 * The number of bits that a Value has for its origin.
 */
inline constexpr unsigned kSecretOriginBits = 2;

/**
 * The highest origin that the bits of a Value hold. It is no enumerator of
 * SecretOrigin, so a writer masks it under every policy.
 */
inline constexpr SecretOrigin kUnlistedSecretOrigin{(1u << kSecretOriginBits) - 1};

/**
 * Reports whether @p origin is an enumerator of SecretOrigin.
 *
 * @param origin The origin to look up.
 * @return True if SecretOrigin names @p origin.
 */
[[nodiscard]] constexpr bool
isListedSecretOrigin(SecretOrigin origin) noexcept
{
    // The build refuses a switch that misses an enumerator, so this names each one.
    switch (origin)
    {
        case SecretOrigin::None:
        case SecretOrigin::Reply:
        case SecretOrigin::Request:
            return true;
    }
    return false;
}

/**
 * Reports whether the bits of a Value hold each enumerator of SecretOrigin
 * and leave kUnlistedSecretOrigin free.
 *
 * @return True if each enumerator is below kUnlistedSecretOrigin.
 */
[[nodiscard]] consteval bool
secretOriginsFitTheMark() noexcept
{
    for (unsigned raw = std::to_underlying(kUnlistedSecretOrigin);
         raw <= std::numeric_limits<std::underlying_type_t<SecretOrigin>>::max();
         ++raw)
    {
        if (isListedSecretOrigin(static_cast<SecretOrigin>(raw)))
            return false;
    }
    return true;
}

}  // namespace detail

static_assert(
    detail::secretOriginsFitTheMark(),
    "An enumerator of SecretOrigin needs more bits than kSecretOriginBits");

/**
 * Selects which secrets a writer reveals.
 *
 * A writer replaces a secret with the secret mask, whatever the type of the
 * value, unless its policy reveals a secret of that origin. See
 * Value::secretOrigin().
 *
 * to_string(), pretty(), FastWriter and StyledWriter take a policy. The
 * stream writers (stream(), StyledStreamWriter, operator<<) take none and
 * mask every secret.
 */
enum class SecretPolicy {
    /**
     * Masks every secret. Use it for a log line and for a stream.
     */
    Mask,

    /**
     * Reveals a secret of a reply (SecretOrigin::Reply). Use it for the
     * reply that returns a generated key to the client that asked for it.
     */
    RevealReply,

    /**
     * Reveals every secret. Use it only when a client sends its own request.
     */
    RevealAll,
};

/**
 * Gives @p origin to each member, at every depth, whose name is in
 * kSecretFields, whatever its type. A marked member is not descended into.
 * A member that has a higher origin keeps it.
 *
 * Call it one time, where the text is parsed. The recursion is as deep as
 * the value, which json::Reader limits to kNestLimit.
 *
 * @param value The parsed value. Only an object or an array has members.
 * @param origin The origin that each secret member gets. A value that is no
 *        enumerator is stored as detail::kUnlistedSecretOrigin, which
 *        every writer masks.
 */
void
markSecretMembers(Value& value, SecretOrigin origin);

/**
 * Reports whether each member of a value whose name is a secret field has
 * the origin @p origin.
 *
 * @param value The value to inspect.
 * @param origin The origin that each secret member must have.
 * @return True if every member with a name of kSecretFields has exactly
 *         @p origin. False if one has another origin or no mark. A member
 *         inside a marked member is not inspected.
 */
[[nodiscard]] bool
secretMembersHaveOrigin(Value const& value, SecretOrigin origin);

}  // namespace json
