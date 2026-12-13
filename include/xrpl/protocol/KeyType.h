#pragma once

#include <optional>
#include <string>

namespace xrpl {

enum class KeyType {
    Secp256k1 = 0,
    Ed25519 = 1,
    P256 = 2,
    Dilithium = 3,
    UOV = 4,
    Falcon = 5,
    Sphincs = 6,
    Shrincs = 7,
    MLDSA65 = 8,
};

// P256 keys live in passkey authenticators, so no RPC key_type selects one.
inline std::optional<KeyType>
keyTypeFromString(std::string const& s)
{
    if (s == "secp256k1")
        return KeyType::Secp256k1;

    if (s == "ed25519")
        return KeyType::Ed25519;

    if (s == "dilithium")
        return KeyType::Dilithium;
    if (s == "uov")
        return KeyType::UOV;
    if (s == "falcon")
        return KeyType::Falcon;
    if (s == "sphincs")
        return KeyType::Sphincs;
    if (s == "shrincs")
        return KeyType::Shrincs;
    if (s == "ml-dsa-65")
        return KeyType::MLDSA65;

    return {};
}

inline char const*
to_string(KeyType type)
{
    if (type == KeyType::Secp256k1)
        return "secp256k1";

    if (type == KeyType::Ed25519)
        return "ed25519";

    if (type == KeyType::P256)
        return "p256";
    if (type == KeyType::Dilithium)
        return "dilithium";
    if (type == KeyType::UOV)
        return "uov";
    if (type == KeyType::Falcon)
        return "falcon";
    if (type == KeyType::Sphincs)
        return "sphincs";
    if (type == KeyType::Shrincs)
        return "shrincs";
    if (type == KeyType::MLDSA65)
        return "ml-dsa-65";

    return "INVALID";
}

template <class Stream>
inline Stream&
operator<<(Stream& s, KeyType type)
{
    return s << to_string(type);
}

}  // namespace xrpl
