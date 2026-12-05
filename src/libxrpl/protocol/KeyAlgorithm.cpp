#include <xrpl/protocol/KeyAlgorithm.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/detail/KeyOperations.h>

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

KeyOperations const&
keyOperations(KeyAlgorithm const& algorithm)
{
    static constexpr std::array kOperations{
#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

#define KEY_ALGORITHM(type, ...) &detail::k##type##Operations,

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")
    };

    XRPL_ASSERT(
        &algorithm >= kKeyAlgorithms.data() &&
            &algorithm < kKeyAlgorithms.data() + kKeyAlgorithms.size(),
        "xrpl::keyOperations : algorithm is a row of the table");

    return *kOperations[&algorithm - kKeyAlgorithms.data()];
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
        return publicKey.size() == algorithm.publicKeyBytes &&
            (algorithm.headers.empty() || std::ranges::contains(algorithm.headers, publicKey[0]));
    });
    return iter == kKeyAlgorithms.end() ? nullptr : &*iter;
}

KeyAlgorithm const*
keyAlgorithmFor(Slice const& publicKey, KeyRoles roles, EnabledAlgorithms const& enabled)
{
    auto const* const algorithm = keyAlgorithmOf(publicKey);
    if (algorithm == nullptr || !algorithm->roles.intersects(roles) ||
        !enabled.contains(*algorithm))
        return nullptr;
    return algorithm;
}

}  // namespace xrpl
