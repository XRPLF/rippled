#include <xrpl/json/to_string.h>

#include <xrpl/json/Secret.h>
#include <xrpl/json/json_writer.h>

#include <string>

namespace json {

std::string
to_string(Value const& value, SecretPolicy policy)
{
    return FastWriter{policy}.write(value);
}

std::string
pretty(Value const& value, SecretPolicy policy)
{
    return StyledWriter{policy}.write(value);
}

}  // namespace json
