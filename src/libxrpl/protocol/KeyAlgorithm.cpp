#include <xrpl/protocol/KeyAlgorithm.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Rules.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace xrpl {

EnabledAlgorithms
EnabledAlgorithms::fromRules(Rules const& rules)
{
    EnabledAlgorithms result;
    for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
    {
        auto const* const amendment = kKeyAlgorithms[i].amendment;
        if (amendment == nullptr || rules.enabled(*amendment))
            result.rows_ |= std::uint32_t{1} << i;
    }
    return result;
}

KeyAlgorithm const*
keyAlgorithm(KeyType type)
{
    auto const iter = std::ranges::find(kKeyAlgorithms, type, &KeyAlgorithm::type);
    return iter == kKeyAlgorithms.end() ? nullptr : &*iter;
}

KeyAlgorithm const*
keyAlgorithmOf(Slice const& publicKey)
{
    if (publicKey.empty())
        return nullptr;

    auto const iter = std::ranges::find_if(kKeyAlgorithms, [&publicKey](auto const& algorithm) {
        return publicKey.size() == algorithm.publicKeySize &&
            (algorithm.headers.empty() || std::ranges::contains(algorithm.headers, publicKey[0]));
    });
    return iter == kKeyAlgorithms.end() ? nullptr : &*iter;
}

KeyAlgorithm const*
keyAlgorithmFor(KeyRole roles, EnabledAlgorithms enabled, Slice const& publicKey)
{
    auto const* const algorithm = keyAlgorithmOf(publicKey);
    if (algorithm == nullptr || !intersects(algorithm->roles, roles) ||
        !enabled.contains(*algorithm))
        return nullptr;
    return algorithm;
}

}  // namespace xrpl
