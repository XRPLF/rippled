/*
    This file is part of xahaud: https://github.com/Xahau/xahaud
    Copyright (c) 2026 XRPL Labs

    Permission to use, copy, modify, and/or distribute this software for any
    purpose  with  or without fee is hereby granted, provided that the above
    copyright notice and this permission notice appear in all copies.

    THE  SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
    WITH  REGARD  TO  THIS  SOFTWARE  INCLUDING  ALL  IMPLIED  WARRANTIES  OF
    MERCHANTABILITY  AND  FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
    ANY  SPECIAL ,  DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
    WHATSOEVER  RESULTING  FROM  LOSS  OF USE, DATA OR PROFITS, WHETHER IN AN
    ACTION  OF  CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
    OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
//==============================================================================

#include <xrpl/protocol/PQPublicKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/hardened_hash.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/pqov.h>
#include <xrpl/protocol/digest.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl::pq {

namespace {

// OV(256,119,45)-pkc.
constexpr std::size_t kUovIpCpkBytes = 46591;
constexpr std::size_t kUovIpPkBytes = 321300;
constexpr std::size_t kUovIpSkBytes = 278087;

// The number of expanded account keys (321,300 bytes each) kept in memory:
// about 20.6 MB.
constexpr std::size_t kAccountKeyCacheEntries = 64;

// The number of expanded keys of unlisted validators' verified manifests
// kept in memory: about 20.6 MB.
constexpr std::size_t kManifestKeyCacheEntries = 64;

// One pqov implementation. Every implementation computes the same functions;
// only the speed differs.
struct Implementation
{
    char const* name;
    int (*keypair)(std::uint8_t*, std::uint8_t*, std::uint8_t const*);
    int (*expandSk)(std::uint8_t*, std::uint8_t const*);
    int (*sign)(std::uint8_t*, std::uint8_t const*, std::uint8_t const*, std::size_t);
    int (*expandPk)(std::uint8_t*, std::uint8_t const*);
    int (*verify)(std::uint8_t const*, std::size_t, std::uint8_t const*, std::uint8_t const*);
};

Implementation
chooseImplementation() noexcept
{
#if PQOV_HAVE_AVX2
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("aes"))
    {
        return {
            .name = "avx2",
            .keypair = pqov_uov_Ip_pkc_avx2_generate_keypair_pkc,
            .expandSk = pqov_uov_Ip_pkc_avx2_expand_sk,
            .sign = pqov_uov_Ip_pkc_avx2_ov_sign,
            .expandPk = pqov_uov_Ip_pkc_avx2_expand_pk,
            .verify = pqov_uov_Ip_pkc_avx2_ov_verify,
        };
    }
#endif
#if PQOV_HAVE_NEON
    // Every AArch64 CPU has NEON.
    return {
        .name = "neon",
        .keypair = pqov_uov_Ip_pkc_neon_generate_keypair_pkc,
        .expandSk = pqov_uov_Ip_pkc_neon_expand_sk,
        .sign = pqov_uov_Ip_pkc_neon_ov_sign,
        .expandPk = pqov_uov_Ip_pkc_neon_expand_pk,
        .verify = pqov_uov_Ip_pkc_neon_ov_verify,
    };
#else
    return {
        .name = "portable",
        .keypair = pqov_uov_Ip_pkc_ref_generate_keypair_pkc,
        .expandSk = pqov_uov_Ip_pkc_ref_expand_sk,
        .sign = pqov_uov_Ip_pkc_ref_ov_sign,
        .expandPk = pqov_uov_Ip_pkc_ref_expand_pk,
        .verify = pqov_uov_Ip_pkc_ref_ov_verify,
    };
#endif
}

Implementation const&
implementation() noexcept
{
    static Implementation const kChosen = chooseImplementation();
    return kChosen;
}

/**
 * Expansions of keys from verified manifests, held by the callers of
 * retainExpandedKey: the current keys of listed and configured validators.
 * An entry lasts while a caller holds its expansion.
 *
 * Entries are matched by all bytes of the key form, so a hit is the key
 * itself. Each key form is on the heap, where the Slice that indexes it
 * stays valid.
 */
class RetainedKeys
{
private:
    struct Held
    {
        std::unique_ptr<Blob const> keyForm;
        std::weak_ptr<std::vector<std::uint8_t> const> expanded;
    };

    Mutex<std::unordered_map<Slice, Held, HardenedHash<>>> keys_;

public:
    ExpandedKey
    find(Slice const& inlineKey)
    {
        auto keys = keys_.lock();
        auto const it = keys->find(inlineKey);
        if (it == keys->end())
            return {};
        if (auto key = it->second.expanded.lock())
            return key;
        keys->erase(it);
        return {};
    }

    void
    retain(Slice const& inlineKey, ExpandedKey const& key)
    {
        auto keys = keys_.lock();
        std::erase_if(*keys, [](auto const& e) { return e.second.expanded.expired(); });
        if (auto const it = keys->find(inlineKey); it != keys->end())
        {
            it->second.expanded = key;
            return;
        }
        auto form = std::make_unique<Blob const>(inlineKey.begin(), inlineKey.end());
        auto const index = makeSlice(*form);
        keys->emplace(index, Held{.keyForm = std::move(form), .expanded = key});
    }
};

/**
 * LRU cache of expanded keys of a bounded size. One holds the keys of
 * PQPublicKey ledger entries whose signatures verified; another holds the
 * keys of unlisted validators' verified manifests.
 *
 * Expanding a compressed key is most of the cost of a verification (27 of
 * 53 µs with NEON, 4,350 of 5,098 µs portable, on an Apple M3 Max). Active
 * accounts and validators verify with the same few keys over and over, so
 * the cache saves the expansion for them. An entry is shared with the
 * verifications using it, so the lock is not held while one runs and an
 * eviction does not free a key in use. Entries are matched by all bytes of
 * the key form, as in RetainedKeys.
 */
class KeyCache
{
private:
    struct Entry
    {
        std::unique_ptr<Blob const> keyForm;
        ExpandedKey expanded;
    };

    struct State
    {
        std::list<Entry> lru;
        std::unordered_map<Slice, std::list<Entry>::iterator, HardenedHash<>> index;
    };

    std::size_t const capacity_;
    Mutex<State> state_;

public:
    explicit KeyCache(std::size_t capacity) : capacity_(capacity)
    {
    }

    ExpandedKey
    find(Slice const& inlineKey)
    {
        auto state = state_.lock();
        auto const it = state->index.find(inlineKey);
        if (it == state->index.end())
            return {};
        state->lru.splice(state->lru.begin(), state->lru, it->second);
        return it->second->expanded;
    }

    bool
    contains(Slice const& inlineKey)
    {
        return state_.lock()->index.contains(inlineKey);
    }

    void
    insert(Slice const& inlineKey, ExpandedKey const& key)
    {
        auto state = state_.lock();
        if (state->index.contains(inlineKey))
            return;
        state->lru.push_front(
            Entry{
                .keyForm = std::make_unique<Blob const>(inlineKey.begin(), inlineKey.end()),
                .expanded = key,
            });
        state->index.emplace(makeSlice(*state->lru.front().keyForm), state->lru.begin());
        while (state->lru.size() > capacity_)
        {
            state->index.erase(makeSlice(*state->lru.back().keyForm));
            state->lru.pop_back();
        }
    }
};

RetainedKeys&
retainedKeys()
{
    static RetainedKeys keys;
    return keys;
}

KeyCache&
accountKeyCache()
{
    static KeyCache cache(kAccountKeyCacheEntries);
    return cache;
}

KeyCache&
manifestKeyCache()
{
    static KeyCache cache(kManifestKeyCacheEntries);
    return cache;
}

// The number of expansions expandUovIp has made.
std::atomic<std::uint64_t> gExpansions{0};

// The expansion of a UovIp key form, made now; null when the key does not
// expand.
ExpandedKey
expandUovIp(Slice const& inlineKey)
{
    gExpansions.fetch_add(1, std::memory_order_relaxed);
    auto expanded = std::make_shared<std::vector<std::uint8_t>>(kUovIpPkBytes);
    if (implementation().expandPk(expanded->data(), rawKey(inlineKey).data()) != 0)
        return {};
    return expanded;
}

bool
verifyUovIp(ExpandedKey const& pk, Slice const& msg, Slice const& sig)
{
    return implementation().verify(msg.data(), msg.size(), sig.data(), pk->data()) == 0;
}

}  // namespace

class ExpandedSecretKey
{
private:
    std::vector<std::uint8_t> bytes_;

public:
    ExpandedSecretKey() : bytes_(kUovIpSkBytes)
    {
    }

    ~ExpandedSecretKey()
    {
        secureErase(bytes_.data(), bytes_.size());
    }

    ExpandedSecretKey(ExpandedSecretKey const&) = delete;
    ExpandedSecretKey&
    operator=(ExpandedSecretKey const&) = delete;
    ExpandedSecretKey(ExpandedSecretKey&&) = delete;
    ExpandedSecretKey&
    operator=(ExpandedSecretKey&&) = delete;

    std::uint8_t*
    data() noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] std::uint8_t const*
    data() const noexcept
    {
        return bytes_.data();
    }
};

bool
isEnabled(Rules const& rules)
{
    return rules.enabled(featureQuantumUOV);
}

std::optional<KeyType>
keyTypeFromByte(std::uint8_t b) noexcept
{
    switch (b)
    {
        case static_cast<std::uint8_t>(KeyType::UovIp):
            return KeyType::UovIp;
        default:
            return std::nullopt;
    }
}

std::size_t
publicKeyBytes(KeyType t) noexcept
{
    switch (t)
    {
        case KeyType::UovIp:
            return kUovIpCpkBytes;
    }
    return 0;
}

std::size_t
signatureBytes(KeyType t) noexcept
{
    switch (t)
    {
        case KeyType::UovIp:
            return kSignatureBytes;
    }
    return 0;
}

std::size_t
expandedPublicKeyBytes(KeyType t) noexcept
{
    switch (t)
    {
        case KeyType::UovIp:
            return kUovIpPkBytes;
    }
    return 0;
}

std::optional<KeyType>
inlineKeyType(Slice const& key) noexcept
{
    if (key.size() < 2 || key[0] != kInlinePrefix)
        return std::nullopt;
    auto const t = keyTypeFromByte(key[1]);
    if (!t || key.size() != 2 + publicKeyBytes(*t))
        return std::nullopt;
    return t;
}

bool
isKeyReference(Slice const& key) noexcept
{
    return key.size() == kReferenceBytes && key[0] == kReferencePrefix;
}

bool
isValidatorReference(Slice const& key) noexcept
{
    return key.size() == kValidatorReferenceBytes && key[0] == kValidatorReferencePrefix;
}

AccountID
referenceAccountID(Slice const& ref) noexcept
{
    return AccountID::fromVoid(ref.data() + 1);
}

std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules)
{
    if (isKeyAllowed(key, KeyRole::Account, rules))
        return xrpl::calcAccountID(PublicKey(key));

    if (isEnabled(rules) && isKeyReference(key))
        return referenceAccountID(key);

    return std::nullopt;
}

AccountID
calcAccountID(Slice const& inlineKey) noexcept
{
    static_assert(AccountID::kBytes == sizeof(RipeshaHasher::result_type));
    RipeshaHasher rsh;
    rsh(inlineKey.data(), inlineKey.size());
    return AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(rsh));
}

uint256
calcKeyHash(Slice const& inlineKey) noexcept
{
    return sha512Half(inlineKey);
}

Blob
makeInlineKey(KeyType t, Slice const& rawKey)
{
    Blob b;
    b.reserve(2 + rawKey.size());
    b.push_back(kInlinePrefix);
    b.push_back(static_cast<std::uint8_t>(t));
    b.insert(b.end(), rawKey.begin(), rawKey.end());
    return b;
}

Blob
makeReference(AccountID const& id)
{
    Blob b;
    b.reserve(kReferenceBytes);
    b.push_back(kReferencePrefix);
    b.insert(b.end(), id.begin(), id.end());
    return b;
}

Blob
makeValidatorReference(Slice const& inlineKey)
{
    auto const hash = calcKeyHash(inlineKey);
    Blob b;
    b.reserve(kValidatorReferenceBytes);
    b.push_back(kValidatorReferencePrefix);
    b.insert(b.end(), hash.begin(), hash.end());
    return b;
}

ExpandedKey
retainExpandedKey(Slice const& inlineKey, ExpandedKey const& known) noexcept
{
    auto const t = inlineKeyType(inlineKey);
    if (!t)
        return {};
    try
    {
        switch (*t)
        {
            case KeyType::UovIp: {
                auto pk = retainedKeys().find(inlineKey);
                if (!pk)
                    pk = manifestKeyCache().find(inlineKey);
                if (!pk)
                    pk = known ? known : expandUovIp(inlineKey);
                if (pk)
                    retainedKeys().retain(inlineKey, pk);
                return pk;
            }
        }
    }
    catch (std::exception const&)
    {
        // A key that cannot be allocated is not retained.
        return {};
    }
    return {};
}

ExpandedKey
cacheManifestKey(Slice const& inlineKey, ExpandedKey const& known) noexcept
{
    auto const t = inlineKeyType(inlineKey);
    if (!t)
        return {};
    try
    {
        switch (*t)
        {
            case KeyType::UovIp: {
                if (auto pk = retainedKeys().find(inlineKey))
                    return pk;
                if (auto pk = manifestKeyCache().find(inlineKey))
                    return pk;
                auto pk = known ? known : expandUovIp(inlineKey);
                if (pk)
                    manifestKeyCache().insert(inlineKey, pk);
                return pk;
            }
        }
    }
    catch (std::exception const&)
    {
        // As in retainExpandedKey().
        return {};
    }
    return {};
}

ExpandedKey
verifyExpanded(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept
{
    auto const t = inlineKeyType(inlineKey);
    if (!t || sig.size() != signatureBytes(*t))
        return {};
    try
    {
        switch (*t)
        {
            case KeyType::UovIp: {
                auto pk = retainedKeys().find(inlineKey);
                if (!pk)
                    pk = manifestKeyCache().find(inlineKey);
                if (!pk)
                    pk = expandUovIp(inlineKey);
                if (pk && verifyUovIp(pk, msg, sig))
                    return pk;
                return {};
            }
        }
    }
    catch (std::exception const&)
    {
        // Allocating an expanded key can fail; a key that cannot be expanded
        // verifies nothing.
        return {};
    }
    return {};
}

bool
verify(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept
{
    return static_cast<bool>(verifyExpanded(inlineKey, msg, sig));
}

bool
verifyLedgerKey(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept
{
    auto const t = inlineKeyType(inlineKey);
    if (!t || sig.size() != signatureBytes(*t))
        return false;
    try
    {
        switch (*t)
        {
            case KeyType::UovIp: {
                if (auto const pk = accountKeyCache().find(inlineKey))
                    return verifyUovIp(pk, msg, sig);
                auto const pk = expandUovIp(inlineKey);
                if (!pk || !verifyUovIp(pk, msg, sig))
                    return false;
                accountKeyCache().insert(inlineKey, pk);
                return true;
            }
        }
    }
    catch (std::exception const&)
    {
        // As in verify().
        return false;
    }
    return false;
}

std::uint64_t
expansionCount() noexcept
{
    return gExpansions.load(std::memory_order_relaxed);
}

bool
isExpansionCached(Slice const& inlineKey) noexcept
{
    if (!isInlineKey(inlineKey))
        return false;
    try
    {
        return retainedKeys().find(inlineKey) || manifestKeyCache().contains(inlineKey) ||
            accountKeyCache().contains(inlineKey);
    }
    catch (std::exception const&)
    {
        return false;
    }
}

uint256
seedFromFamilySeed(Seed const& seed)
{
    return sha512HalfS(Slice(seed.data(), seed.size()));
}

std::optional<Blob>
publicKeyFromSeed(KeyType t, Slice const& seed)
{
    if (t != KeyType::UovIp || seed.size() != kSeedBytes)
        return std::nullopt;
    Blob raw(kUovIpCpkBytes);
    ExpandedSecretKey sk;
    if (implementation().keypair(raw.data(), sk.data(), seed.data()) != 0)
        return std::nullopt;
    return makeInlineKey(t, makeSlice(raw));
}

std::optional<Blob>
sign(KeyType t, Slice const& seed, Slice const& msg)
{
    auto const sk = expandSecretKey(t, seed);
    if (!sk)
        return std::nullopt;
    return sign(*sk, msg);
}

std::shared_ptr<ExpandedSecretKey const>
expandSecretKey(KeyType t, Slice const& seed)
{
    if (t != KeyType::UovIp || seed.size() != kSeedBytes)
        return nullptr;
    auto sk = std::make_shared<ExpandedSecretKey>();
    if (implementation().expandSk(sk->data(), seed.data()) != 0)
        return nullptr;
    return sk;
}

std::optional<Blob>
sign(ExpandedSecretKey const& sk, Slice const& msg)
{
    Blob sig(kSignatureBytes);
    if (implementation().sign(sig.data(), sk.data(), msg.data(), msg.size()) != 0)
        return std::nullopt;
    return sig;
}

char const*
implementationName() noexcept
{
    return implementation().name;
}

}  // namespace xrpl::pq
