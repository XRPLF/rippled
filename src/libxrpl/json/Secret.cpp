#include <xrpl/json/Secret.h>

#include <xrpl/json/json_value.h>

#include <algorithm>
#include <string_view>

namespace json {

namespace {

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
