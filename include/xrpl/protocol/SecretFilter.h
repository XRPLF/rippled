#pragma once

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

#include <array>
#include <string_view>

namespace xrpl::rpc {

/**
 * Names of the RPC fields that carry a secret, in a request or in a reply.
 *
 * The filter masks a member by its name alone, so it also masks a member
 * that has one of these names and is not a secret. `master_key` is a seed
 * in the `wallet_propose` reply and a public key in the `manifest` and
 * `validator_info` replies and in the `manifests` and `validations`
 * streams. `username` is a credential of a `subscribe` request and the name
 * of the caller in the `ping` reply. `url` is the address of a `subscribe`
 * request, which can hold a login, as in
 * `scheme://username:password@hostname/`. A name cannot tell them apart,
 * and to mask a public value costs less than to show a secret.
 */
inline constexpr auto kSecretFields = std::to_array<std::string_view>({
    jss::admin_password.cStr(),
    jss::admin_user.cStr(),
    jss::master_key.cStr(),
    jss::master_seed.cStr(),
    jss::master_seed_hex.cStr(),
    jss::passphrase.cStr(),
    jss::password.cStr(),
    jss::secret.cStr(),
    jss::seed.cStr(),
    jss::seed_hex.cStr(),
    jss::url.cStr(),
    jss::url_password.cStr(),
    jss::url_username.cStr(),
    jss::username.cStr(),
    jss::validation_key.cStr(),
    jss::validation_private_key.cStr(),
    jss::validation_seed.cStr(),
});

/**
 * The string that the filter puts in place of a secret.
 */
inline constexpr std::string_view kSecretMask = "<masked>";

/**
 * Reports whether a member name is one of kSecretFields.
 *
 * @param name The member name to look up. The match is exact.
 * @return True if @p name is a secret field.
 */
[[nodiscard]] bool
isSecretField(std::string_view name);

/**
 * Returns @p value with each member whose name is in kSecretFields replaced
 * by the string kSecretMask, at every depth, also inside arrays and
 * whatever the type of the member. A replaced member is not descended into.
 *
 * Use it for a log line and for a request that a reply echoes. A caller
 * that needs the value no more passes an rvalue, which makes no copy.
 *
 * @param value The value to filter, taken by copy or by move. Only an
 *        object or an array has members.
 * @return The filtered value.
 *
 * The value itself has no name, so it is never replaced. The recursion is
 * as deep as the value, as the copy and the destruction of a json::Value
 * are. json::Reader limits a parsed value to json::Reader::kNestLimit
 * levels.
 */
[[nodiscard]] json::Value
maskSecrets(json::Value value);

}  // namespace xrpl::rpc
