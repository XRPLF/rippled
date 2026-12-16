#include <xrpl/protocol/KeyForm.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/digest.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace xrpl {

KeyAlgorithm const*
keyAlgorithmOfKeyFormType(std::uint8_t type) noexcept
{
    if (type == 0)
        return nullptr;

    auto const iter = std::ranges::find(kKeyAlgorithms, type, &KeyAlgorithm::keyFormType);
    return iter == kKeyAlgorithms.end() ? nullptr : &*iter;
}

KeyAlgorithm const*
keyAlgorithmOfKeyForm(Slice const& key) noexcept
{
    if (key.size() < 2 || key[0] != kKeyFormPrefix)
        return nullptr;

    auto const* const algorithm = keyAlgorithmOfKeyFormType(key[1]);
    if (algorithm == nullptr || key.size() != 2 + algorithm->publicKeySize)
        return nullptr;

    if (!algorithm->headers.empty() &&
        (key.size() == 2 || !std::ranges::contains(algorithm->headers, key[2])))
        return nullptr;

    return algorithm;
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
    XRPL_ASSERT(
        isAccountReference(ref), "xrpl::accountReferenceKeyID : input is an account reference");
    return AccountID::fromVoid(ref.data() + 1);
}

UInt256
validatorReferenceKeyHash(Slice const& ref) noexcept
{
    XRPL_ASSERT(
        isValidatorReference(ref),
        "xrpl::validatorReferenceKeyHash : input is a validator reference");
    return UInt256::fromVoid(ref.data() + 1);
}

Blob
makeKeyForm(KeyAlgorithm const& algorithm, Slice const& rawKey)
{
    XRPL_ASSERT(algorithm.keyFormType != 0, "xrpl::makeKeyForm : algorithm has a key form");
    XRPL_ASSERT(
        rawKey.size() == algorithm.publicKeySize, "xrpl::makeKeyForm : key size of the algorithm");
    Blob b;
    b.reserve(2 + rawKey.size());
    b.push_back(kKeyFormPrefix);
    b.push_back(algorithm.keyFormType);
    b.insert(b.end(), rawKey.begin(), rawKey.end());
    return b;
}

AccountID
calcKeyID(KeyAlgorithm const& algorithm, Slice const& rawKey)
{
    static_assert(AccountID::kBytes == sizeof(RipeshaHasher::result_type));
    RipeshaHasher rsh;
    if (algorithm.keyIdRule == KeyIdRule::KeyForm)
    {
        XRPL_ASSERT(algorithm.keyFormType != 0, "xrpl::calcKeyID : algorithm has a key form");
        std::array<std::uint8_t, 2> const prefix{kKeyFormPrefix, algorithm.keyFormType};
        rsh(prefix.data(), prefix.size());
    }
    rsh(rawKey.data(), rawKey.size());
    return AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(rsh));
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
    XRPL_ASSERT(
        keyForm.size() >= 2 && keyForm[0] == kKeyFormPrefix,
        "xrpl::makeValidatorReference : input has the key form prefix");
    auto const hash = sha512Half(keyForm);
    Blob b;
    b.reserve(kValidatorReferenceBytes);
    b.push_back(kValidatorReferencePrefix);
    b.insert(b.end(), hash.begin(), hash.end());
    return b;
}

Slice
rawKey(Slice const& keyForm) noexcept
{
    XRPL_ASSERT(
        keyForm.size() >= 2 && keyForm[0] == kKeyFormPrefix,
        "xrpl::rawKey : input has the key form prefix");
    return Slice(keyForm.data() + 2, keyForm.size() - 2);
}

}  // namespace xrpl
