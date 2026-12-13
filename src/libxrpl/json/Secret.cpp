#include <xrpl/json/Secret.h>

#include <xrpl/json/json_value.h>

#include <algorithm>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

namespace json {

namespace {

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
    for (unsigned raw = std::to_underlying(detail::kUnlistedSecretOrigin);
         raw <= std::numeric_limits<std::underlying_type_t<SecretOrigin>>::max();
         ++raw)
    {
        if (isListedSecretOrigin(static_cast<SecretOrigin>(raw)))
            return false;
    }
    return true;
}

static_assert(
    secretOriginsFitTheMark(),
    "An enumerator of SecretOrigin needs more bits than kSecretOriginBits");

/**
 * Reports whether @p name is one of kSecretFields.
 *
 * @param name The member name to look up.
 * @return True if @p name is a secret field.
 */
bool
isSecretField(std::string_view name)
{
    return std::ranges::contains(kSecretFields, name);
}

}  // namespace

void
markSecretMembers(Value& value, SecretOrigin origin)
{
    if (!value.isObject() && !value.isArray())
        return;

    // The bits of a Value would cut a higher origin to a lower one, which a writer can reveal.
    origin = std::min(origin, detail::kUnlistedSecretOrigin);

    for (auto it = value.begin(); it != value.end(); ++it)
    {
        // A writer replaces a secret whatever it holds, so it is not descended into.
        if (isSecretField(it.memberName()))
        {
            // A member that has a higher origin keeps it, so a second call never reveals it.
            (*it).secretOrigin_ = std::max((*it).secretOrigin_, origin);
        }
        else
        {
            markSecretMembers(*it, origin);
        }
    }
}

bool
secretMembersHaveOrigin(Value const& value, SecretOrigin origin)
{
    if (!value.isObject() && !value.isArray())
        return true;

    for (auto it = value.begin(); it != value.end(); ++it)
    {
        if (isSecretField(it.memberName()))
        {
            if ((*it).secretOrigin() != origin)
                return false;
        }
        else if (!secretMembersHaveOrigin(*it, origin))
        {
            return false;
        }
    }
    return true;
}

}  // namespace json
