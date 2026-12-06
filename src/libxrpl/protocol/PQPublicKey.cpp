#include <xrpl/protocol/PQPublicKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/digest.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace xrpl::pq {

bool
isEnabled(Rules const& rules)
{
    return rules.enabled(featureQuantum);
}

std::optional<ParameterSet>
keyFormParameterSet(Slice const& key) noexcept
{
    if (key.size() != 2 + PublicKey::kDilithiumSize || key[0] != kKeyFormPrefix ||
        key[1] != std::to_underlying(ParameterSet::MlDsa44))
        return std::nullopt;
    return ParameterSet::MlDsa44;
}

bool
isAccountReference(Slice const& key) noexcept
{
    return key.size() == kAccountReferenceBytes && key[0] == kAccountReferencePrefix;
}

bool
isValidatorReference(Slice const& key) noexcept
{
    return key.size() == kValidatorReferenceBytes && key[0] == kValidatorReferencePrefix;
}

AccountID
accountReferenceKeyID(Slice const& ref) noexcept
{
    return AccountID::fromVoid(ref.data() + 1);
}

bool
isSigningKey(Slice const& key, Rules const& rules)
{
    return xrpl::publicKeyType(key, rules) || (isEnabled(rules) && isAccountReference(key));
}

std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules)
{
    if (!isSigningKey(key, rules))
        return std::nullopt;

    return isAccountReference(key) ? accountReferenceKeyID(key)
                                   : xrpl::calcAccountID(PublicKey(key));
}

AccountID
calcKeyID([[maybe_unused]] ParameterSet type, Slice const& rawKey) noexcept
{
    static_assert(AccountID::kBytes == sizeof(RipeshaHasher::result_type));
    // MlDsa44 is the only type. Its key id is the AccountID of the key, so an account whose
    // master key it is signs by reference with no key change.
    RipeshaHasher rsh;
    rsh(rawKey.data(), rawKey.size());
    return AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(rsh));
}

Blob
makeKeyForm(ParameterSet type, Slice const& rawKey)
{
    Blob b;
    b.reserve(2 + rawKey.size());
    b.push_back(kKeyFormPrefix);
    b.push_back(std::to_underlying(type));
    b.insert(b.end(), rawKey.begin(), rawKey.end());
    return b;
}

Blob
makeAccountReference(AccountID const& id)
{
    Blob b;
    b.reserve(kAccountReferenceBytes);
    b.push_back(kAccountReferencePrefix);
    b.insert(b.end(), id.begin(), id.end());
    return b;
}

Blob
makeValidatorReference(Slice const& keyForm)
{
    auto const hash = sha512Half(keyForm);
    Blob b;
    b.reserve(kValidatorReferenceBytes);
    b.push_back(kValidatorReferencePrefix);
    b.insert(b.end(), hash.begin(), hash.end());
    return b;
}

}  // namespace xrpl::pq
