#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/AccountID.h>

#include <optional>

namespace xrpl {
class Rules;
}  // namespace xrpl

/**
 * The rules for a key that is published once in a PQPublicKey ledger entry
 * and then named by an account reference. The byte forms are in KeyForm.h.
 * A reference verifies no signature: it names the key that does.
 */
namespace xrpl::pq {

/**
 * Whether the rules accept a key published in a PQPublicKey entry and its
 * account reference.
 *
 * @param rules The rules in force.
 * @return true when featureQuantum is enabled.
 */
[[nodiscard]] bool
isEnabled(Rules const& rules);

/**
 * Whether a key may sign a transaction under the rules of a ledger: a key
 * that isKeyAllowed(key, KeyRole::Account, rules) accepts, or, while
 * featureQuantum is enabled, an account reference.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return true when signingKeyAccountID(key, rules) names an account.
 */
[[nodiscard]] bool
isSigningKey(Slice const& key, Rules const& rules);

/**
 * The account that a transaction's signing key names: calcAccountID() of a
 * key that isKeyAllowed(key, KeyRole::Account, rules) accepts, or, while
 * featureQuantum is enabled, the key id of an account reference. Any other
 * key, a validator reference among them, names none.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return The account, or std::nullopt when `key` names none.
 */
[[nodiscard]] std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules);

}  // namespace xrpl::pq
