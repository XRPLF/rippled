#include <xrpl/protocol/PQPublicKey.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyForm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>

#include <optional>

namespace xrpl::pq {

bool
isEnabled(Rules const& rules)
{
    return rules.enabled(featureQuantum);
}

bool
isSigningKey(Slice const& key, Rules const& rules)
{
    return xrpl::isKeyAllowed(key, KeyRole::Account, rules) ||
        (isEnabled(rules) && isAccountReference(key));
}

std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules)
{
    if (!isSigningKey(key, rules))
        return std::nullopt;

    return isAccountReference(key) ? accountReferenceKeyID(key)
                                   : xrpl::calcAccountID(PublicKey(key));
}

}  // namespace xrpl::pq
