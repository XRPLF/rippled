#pragma once

#include <xrpl/json/json_value.h>

namespace xrpl {

/**
 * Makes the keys of an account from a seed.
 *
 * @param params The parameters of `wallet_propose`. They are an optional
 *        `key_type`, and the seed as `passphrase`, `seed` or `seed_hex`.
 *        Without one the seed is random.
 * @return The account, its public key, the key type and the seed in three forms
 *         (`master_seed`, `master_seed_hex`, `master_key`), or an error when a
 *         parameter is not valid.
 */
json::Value
walletPropose(json::Value const& params);

}  // namespace xrpl
