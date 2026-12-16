#pragma once

#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>

#include <string>
#include <unordered_map>
#include <utility>

namespace xrpl::test::jtx {

class IOU;

/**
 * The key type of an Account that is made without a key type.
 *
 * @return The key type that the CMake argument `UNIT_TEST_KEY_TYPE` names
 *     (KeyType::Secp256k1 without the argument), unless a DefaultKeyTypeGuard
 *     set another type.
 */
[[nodiscard]] KeyType
defaultKeyType();

/**
 * Set the default account key type for one scope.
 *
 * A test that needs accounts of one key type declares a guard as its first
 * statement. The destructor restores the type that was set before.
 *
 * @note The default is one value for the process. An Account made on another
 *     thread while a guard is in scope gets the type of that guard.
 */
class DefaultKeyTypeGuard
{
private:
    KeyType saved_;

public:
    /**
     * Set the default account key type.
     *
     * @param type The default key type until the guard goes out of scope.
     */
    [[nodiscard]] explicit DefaultKeyTypeGuard(KeyType type);

    /**
     * Restore the default account key type that was set before the guard.
     */
    ~DefaultKeyTypeGuard();

    DefaultKeyTypeGuard(DefaultKeyTypeGuard const&) = delete;
    DefaultKeyTypeGuard&
    operator=(DefaultKeyTypeGuard const&) = delete;
    DefaultKeyTypeGuard(DefaultKeyTypeGuard&&) = delete;
    DefaultKeyTypeGuard&
    operator=(DefaultKeyTypeGuard&&) = delete;
};

/**
 * Immutable cryptographic account descriptor.
 */
class Account
{
private:
    // Tag for access to private contr
    struct PrivateCtorTag
    {
    };

public:
    /**
     * The master account.
     */
    static Account const kMaster;

    Account() = delete;
    Account(Account&&) = default;
    Account(Account const&) = default;
    Account&
    operator=(Account const&) = default;
    Account&
    operator=(Account&&) = default;

    /**
     * Create an account from a simple string name.
     *
     * @param name The name; the keys are made from it.
     * @param type The key type. Without it the account has the type of
     *     defaultKeyType().
     */
    /** @{ */
    Account(std::string name, KeyType type = defaultKeyType());

    Account(char const* name, KeyType type = defaultKeyType()) : Account(std::string(name), type)
    {
    }

    // This constructor needs to be public so `std::pair` can use it when
    // emplacing into the cache. However, it is logically `private`. This is
    // enforced with the `privateTag` parameter.
    Account(std::string name, std::pair<PublicKey, SecretKey> const& keys, Account::PrivateCtorTag);

    /** @} */

    /**
     * Create an Account from an account ID. Should only be used when the
     * secret key is unavailable, such as for pseudo-accounts.
     */
    explicit Account(std::string name, AccountID const& id);

    enum class AcctStringType { Base58Seed, Other };
    /**
     * Create an account from a base58 seed string.  Throws on invalid seed.
     */
    Account(AcctStringType stringType, std::string base58SeedStr);

    /**
     * Return the name
     */
    [[nodiscard]] std::string const&
    name() const
    {
        return name_;
    }

    /**
     * Return the public key.
     */
    [[nodiscard]] PublicKey const&
    pk() const
    {
        return pk_;
    }

    /**
     * Return the secret key.
     */
    [[nodiscard]] SecretKey const&
    sk() const
    {
        return sk_;
    }

    /**
     * Returns the Account ID.
     *
     * The Account ID is the UInt160 hash of the public key.
     */
    [[nodiscard]] AccountID
    id() const
    {
        return id_;
    }

    /**
     * Returns the human readable public key.
     */
    [[nodiscard]] std::string const&
    human() const
    {
        return human_;
    }

    /**
     * Implicit conversion to AccountID.
     *
     * This allows passing an Account
     * where an AccountID is expected.
     */
    operator AccountID() const
    {
        return id_;
    }

    /**
     * Returns an IOU for the specified gateway currency.
     */
    IOU
    operator[](std::string const& s) const;

private:
    static std::unordered_map<std::pair<std::string, KeyType>, Account, beast::Uhash<>> cache;

    // Return the account from the cache & add it to the cache if needed
    static Account
    fromCache(AcctStringType stringType, std::string name, KeyType type);

    std::string name_;
    PublicKey pk_;
    SecretKey sk_;
    AccountID id_;
    std::string human_;  // base58 public key string
};

inline bool
operator==(Account const& lhs, Account const& rhs) noexcept
{
    return lhs.id() == rhs.id();
}

template <class Hasher>
void
hash_append(Hasher& h, Account const& v) noexcept  // NOLINT(readability-identifier-naming)
{
    hash_append(h, v.id());
}

inline auto
operator<=>(Account const& lhs, Account const& rhs) noexcept
{
    return lhs.id() <=> rhs.id();
}

}  // namespace xrpl::test::jtx
