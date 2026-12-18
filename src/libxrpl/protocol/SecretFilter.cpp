#include <xrpl/protocol/SecretFilter.h>

#include <xrpl/json/json_value.h>

#include <algorithm>
#include <string_view>
#include <utility>

namespace xrpl::rpc {

bool
isSecretField(std::string_view name)
{
    return std::ranges::contains(kSecretFields, name);
}

json::Value
maskSecrets(json::Value value)
{
    if (!value.isObject() && !value.isArray())
        return value;

    for (auto it = value.begin(); it != value.end(); ++it)
    {
        // An array element has an empty name, which is no secret field.
        if (isSecretField(it.memberName()))
        {
            *it = kSecretMask;
        }
        else
        {
            // The move in and the move out make no copy of the member.
            *it = maskSecrets(std::move(*it));
        }
    }
    return value;
}

}  // namespace xrpl::rpc
