#pragma once

#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/SecretKey.h>

#include <cstring>

namespace xrpl::test {

/**
 * Compare two SecretKey objects of either size for equality.
 * SecretKey::operator== is deleted, so a named function is used
 * to avoid member-function lookup shadowing free-function overloads.
 */
inline bool
equal(SecretKey const& lhs, SecretKey const& rhs)
{
    return lhs.size() == rhs.size() && isSecretKeySize(lhs.size()) &&
        std::memcmp(lhs.data(), rhs.data(), lhs.size()) == 0;
}

}  // namespace xrpl::test
