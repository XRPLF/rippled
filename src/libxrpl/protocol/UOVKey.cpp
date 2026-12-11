#include <xrpl/protocol/UOVKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/UOVAlgorithm.h>
#include <xrpl/protocol/detail/UOVKeyCache.h>
#include <xrpl/protocol/digest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl::uov {

namespace {

// The number of expanded account keys (321,300 bytes each) kept in memory:
// about 20.6 MB.
constexpr std::size_t kAccountKeyCacheEntries = 64;

// Expansions of keys from verified manifests, held by the callers of
// retainExpandedKey: the signing keys of the manifests that a manifest cache
// holds. An entry lasts while a caller holds its expansion.
//
// Entries are indexed by the key hash. With the lock held, no function
// allocates and none frees an expansion: a map node is built before the lock
// is taken and an ended entry is destroyed after it is released.
class RetainedKeys
{
private:
    using Map = std::map<uint256, std::weak_ptr<std::vector<std::uint8_t> const>>;

    Mutex<Map> keys_;

public:
    // The live expansion held for `keyHash`, or null.
    ExpandedKey
    find(uint256 const& keyHash)
    {
        Map::node_type ended;
        auto keys = keys_.lock();
        auto const it = keys->find(keyHash);
        if (it == keys->end())
            return {};
        if (auto key = it->second.lock())
            return key;
        ended = keys->extract(it);
        return {};
    }

    // Hold `key` for `keyHash` unless a live expansion is held for it
    // already. Returns the expansion the entry names after the call.
    ExpandedKey
    retain(uint256 const& keyHash, ExpandedKey const& key)
    {
        Map single;
        single.emplace(keyHash, key);
        auto node = single.extract(single.begin());
        Map ended;

        auto keys = keys_.lock();
        for (auto it = keys->begin(); it != keys->end();)
        {
            auto const next = std::next(it);
            if (it->second.expired())
                ended.insert(keys->extract(it));
            it = next;
        }
        if (auto const it = keys->find(keyHash); it != keys->end())
        {
            if (auto live = it->second.lock())
                return live;
            // The entry ended after the sweep above.
            it->second.swap(node.mapped());  // LCOV_EXCL_LINE
            return key;                      // LCOV_EXCL_LINE
        }
        keys->insert(std::move(node));
        return key;
    }
};

// One mutex for each of 16 groups of key ids. A thread that finds no
// expansion of a key takes the mutex of the key's id, looks again, and only
// then expands, so that two threads never expand one key at the same time.
// Two keys share a mutex in 1 of 16 cases.
//
// Lock order: a stripe, then the mutex of one cache. No cache mutex is held
// while another mutex is taken.
class ExpansionGate
{
private:
    std::array<std::mutex, 16> stripes_;

public:
    std::mutex&
    of(std::uint8_t firstByte)
    {
        return stripes_[firstByte % stripes_.size()];
    }
};

RetainedKeys&
retainedKeys()
{
    static RetainedKeys keys;
    return keys;
}

// The expansions of the keys of PublishedKey ledger entries whose signatures
// verified, by key id.
detail::KeyCache<AccountID>&
accountKeyCache()
{
    static detail::KeyCache<AccountID> cache(kAccountKeyCacheEntries);
    return cache;
}

ExpansionGate&
expansionGate()
{
    static ExpansionGate gate;
    return gate;
}

// The number of expansions expandUovIp has made.
std::atomic<std::uint64_t> gExpansions{0};

// The expansion of a UovIp public key, made now; null when the key does not
// expand.
ExpandedKey
expandUovIp(Slice const& rawKey)
{
    gExpansions.fetch_add(1);
    auto expanded = std::make_shared<std::vector<std::uint8_t>>(xrpl::detail::kUovIpPkBytes);
    if (!xrpl::detail::uovExpandPublicKey(expanded->data(), rawKey.data()))
        return {};  // LCOV_EXCL_LINE pqov's expand_pk returns 0 for every input
    return expanded;
}

bool
verifyUovIp(ExpandedKey const& pk, Slice const& msg, Slice const& sig)
{
    return xrpl::detail::uovVerify(pk->data(), msg, sig.data());
}

// The expansion of a public key of type `t`, made now; null when the key
// does not expand.
ExpandedKey
expand(ParameterSet t, Slice const& rawKey)
{
    switch (t)
    {
        case ParameterSet::UovIp:
            return expandUovIp(rawKey);
    }
    return {};  // LCOV_EXCL_LINE every ParameterSet has a case
}

// Whether `sig` is a signature of `msg` by the key of type `t` whose
// expansion is `pk`; false for a null `pk`.
bool
verifyWith(ParameterSet t, ExpandedKey const& pk, Slice const& msg, Slice const& sig)
{
    if (!pk)
        return false;  // LCOV_EXCL_LINE pqov's expand_pk returns 0 for every input
    switch (t)
    {
        case ParameterSet::UovIp:
            return verifyUovIp(pk, msg, sig);
    }
    return false;  // LCOV_EXCL_LINE every ParameterSet has a case
}

// Log that a key could not be expanded or held. The log is guarded because
// it can throw too, and its callers are noexcept.
// LCOV_EXCL_START reached only when an allocation fails
void
reportAllocationFailure(char const* where, std::exception const& e) noexcept
{
    try
    {
        JLOG(debugLog().error()) << "UOV: " << where << ": " << e.what();
    }
    catch (...)  // NOLINT(bugprone-empty-catch)
    {
        // Nothing can be reported when reporting is what failed.
    }
}
// LCOV_EXCL_STOP

}  // namespace

class ExpandedSecretKey
{
private:
    std::vector<std::uint8_t> bytes_;

public:
    ExpandedSecretKey() : bytes_(xrpl::detail::kUovIpSkBytes)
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

std::optional<ParameterSet>
parameterSetFromByte(std::uint8_t b) noexcept
{
    switch (b)
    {
        case safeCast<std::uint8_t>(ParameterSet::UovIp):
            return ParameterSet::UovIp;
        default:
            return std::nullopt;
    }
}

std::size_t
publicKeyBytes(ParameterSet t) noexcept
{
    switch (t)
    {
        case ParameterSet::UovIp:
            return xrpl::detail::kUovIpCpkBytes;
    }
    return 0;
}

std::size_t
signatureBytes(ParameterSet t) noexcept
{
    switch (t)
    {
        case ParameterSet::UovIp:
            return kSignatureBytes;
    }
    return 0;
}

std::optional<ParameterSet>
keyFormParameterSet(Slice const& key) noexcept
{
    if (key.size() < 2 || key[0] != kKeyFormPrefix)
        return std::nullopt;
    auto const t = parameterSetFromByte(key[1]);
    if (!t || key.size() != 2 + publicKeyBytes(*t))
        return std::nullopt;
    return t;
}

bool
isAccountReference(Slice const& key) noexcept
{
    return key.size() == kAccountReferenceBytes && key[0] == kAccountReferencePrefix;
}

bool
isValidatorReference(Slice const& key) noexcept
{
    return key.size() == kValidatorReferenceBytes && key[0] == kValidatorReferencePrefix;
}

AccountID
accountReferenceKeyID(Slice const& ref) noexcept
{
    return AccountID::fromVoid(ref.data() + 1);
}

uint256
validatorReferenceKeyHash(Slice const& ref) noexcept
{
    return uint256::fromVoid(ref.data() + 1);
}

AccountID
calcKeyID(Slice const& keyForm) noexcept
{
    static_assert(AccountID::kBytes == sizeof(RipeshaHasher::result_type));
    RipeshaHasher rsh;
    rsh(keyForm.data(), keyForm.size());
    return AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(rsh));
}

AccountID
calcKeyID(ParameterSet type, Slice const& rawKey) noexcept
{
    std::array<std::uint8_t, 2> const head{kKeyFormPrefix, safeCast<std::uint8_t>(type)};
    RipeshaHasher rsh;
    rsh(head.data(), head.size());
    rsh(rawKey.data(), rawKey.size());
    return AccountID::fromRaw(static_cast<RipeshaHasher::result_type>(rsh));
}

uint256
calcKeyHash(Slice const& keyForm) noexcept
{
    return sha512Half(keyForm);
}

Blob
makeKeyForm(ParameterSet t, Slice const& rawKey)
{
    Blob b;
    b.reserve(2 + rawKey.size());
    b.push_back(kKeyFormPrefix);
    b.push_back(safeCast<std::uint8_t>(t));
    b.insert(b.end(), rawKey.begin(), rawKey.end());
    return b;
}

Blob
makeAccountReference(AccountID const& id)
{
    Blob b;
    b.reserve(kAccountReferenceBytes);
    b.push_back(kAccountReferencePrefix);
    b.insert(b.end(), id.begin(), id.end());
    return b;
}

Blob
makeValidatorReference(Slice const& keyForm)
{
    auto const hash = calcKeyHash(keyForm);
    Blob b;
    b.reserve(kValidatorReferenceBytes);
    b.push_back(kValidatorReferencePrefix);
    b.insert(b.end(), hash.begin(), hash.end());
    return b;
}

ExpandedKey
retainExpandedKey(Slice const& keyForm, ExpandedKey const& known) noexcept
{
    if (!isKeyForm(keyForm))
        return {};
    try
    {
        return retainedKeys().retain(calcKeyHash(keyForm), known);
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        // A key that cannot be allocated is not retained.
        reportAllocationFailure("retainExpandedKey", e);
        return {};
    }
    // LCOV_EXCL_STOP
}

Verdict
verify(Slice const& keyForm, Slice const& msg, Slice const& sig) noexcept
{
    auto const t = keyFormParameterSet(keyForm);
    if (!t || sig.size() != signatureBytes(*t))
        return Verdict::Invalid;
    try
    {
        return verifyWith(*t, expand(*t, rawKey(keyForm)), msg, sig) ? Verdict::Valid
                                                                     : Verdict::Invalid;
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        reportAllocationFailure("verify", e);
        return Verdict::Unchecked;
    }
    // LCOV_EXCL_STOP
}

Verification
verifyExpanded(
    uint256 const& keyHash,
    Slice const& keyForm,
    Slice const& msg,
    Slice const& sig) noexcept
{
    auto const t = keyFormParameterSet(keyForm);
    if (!t || sig.size() != signatureBytes(*t))
        return {};
    // The caller takes `keyHash` and `keyForm` from a manifest that is not yet verified, and
    // the expansion that this call returns is held under the key hash of `keyForm`. A key
    // form that `keyHash` does not name verifies nothing.
    if (calcKeyHash(keyForm) != keyHash)
        return {};
    try
    {
        auto pk = retainedKeys().find(keyHash);
        if (!pk)
            pk = expand(*t, rawKey(keyForm));
        if (!verifyWith(*t, pk, msg, sig))
            return {};
        return {.verdict = Verdict::Valid, .expanded = std::move(pk)};
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        reportAllocationFailure("verifyExpanded", e);
        return {.verdict = Verdict::Unchecked, .expanded = {}};
    }
    // LCOV_EXCL_STOP
}

Verdict
verifyManifestKey(
    uint256 const& keyHash,
    Slice const& keyForm,
    Slice const& msg,
    Slice const& sig) noexcept
{
    auto const t = keyFormParameterSet(keyForm);
    if (!t || sig.size() != signatureBytes(*t))
        return Verdict::Invalid;
    try
    {
        auto pk = retainedKeys().find(keyHash);
        if (!pk)
        {
            if (calcKeyHash(keyForm) != keyHash)
                return Verdict::Invalid;
            pk = expand(*t, rawKey(keyForm));
        }
        return verifyWith(*t, pk, msg, sig) ? Verdict::Valid : Verdict::Invalid;
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        reportAllocationFailure("verifyManifestKey", e);
        return Verdict::Unchecked;
    }
    // LCOV_EXCL_STOP
}

std::optional<Verdict>
verifyLedgerKey(
    AccountID const& keyID,
    Slice const& msg,
    Slice const& sig,
    std::function<std::optional<LedgerKey>()> const& readKey)
{
    // Every ParameterSet is UovIp, so every cached expansion is of a UovIp key.
    auto const verifyCached = [&msg, &sig](ExpandedKey const& pk) {
        return sig.size() == signatureBytes(ParameterSet::UovIp) &&
                verifyWith(ParameterSet::UovIp, pk, msg, sig)
            ? Verdict::Valid
            : Verdict::Invalid;
    };
    try
    {
        if (auto const pk = accountKeyCache().find(keyID))
            return verifyCached(pk);
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        reportAllocationFailure("verifyLedgerKey, reading the cache", e);
        return Verdict::Unchecked;
    }
    // LCOV_EXCL_STOP

    auto const key = readKey();
    if (!key)
        return std::nullopt;
    // The ledger, or whoever answered, is not trusted: the key must be the
    // one that the key id names.
    if (key->rawKey.size() != publicKeyBytes(key->type) ||
        sig.size() != signatureBytes(key->type) || calcKeyID(key->type, key->rawKey) != keyID)
        return Verdict::Invalid;
    try
    {
        std::lock_guard const stripe(expansionGate().of(*keyID.data()));
        if (auto const pk = accountKeyCache().find(keyID))
            return verifyCached(pk);
        auto const pk = expand(key->type, key->rawKey);
        if (!verifyWith(key->type, pk, msg, sig))
            return Verdict::Invalid;
        try
        {
            accountKeyCache().insert(keyID, pk);
        }
        // LCOV_EXCL_START reached only when an allocation fails
        catch (std::exception const& e)
        {
            // The signature verified; the key is only not cached.
            reportAllocationFailure("verifyLedgerKey, caching the key", e);
        }
        // LCOV_EXCL_STOP
        return Verdict::Valid;
    }
    // LCOV_EXCL_START reached only when an allocation fails
    catch (std::exception const& e)
    {
        reportAllocationFailure("verifyLedgerKey", e);
        return Verdict::Unchecked;
    }
    // LCOV_EXCL_STOP
}

namespace detail {

std::uint64_t
expansionCount() noexcept
{
    return gExpansions.load();
}

bool
isExpansionCached(Slice const& keyForm) noexcept
{
    if (!isKeyForm(keyForm))
        return false;
    return retainedKeys().find(calcKeyHash(keyForm)) ||
        accountKeyCache().contains(calcKeyID(keyForm));
}

char const*
implementationName() noexcept
{
    return xrpl::detail::uovImplementationName();
}

}  // namespace detail

uint256
seedFromFamilySeed(Seed const& seed)
{
    return sha512HalfS(Slice(seed.data(), seed.size()));
}

std::optional<Blob>
publicKeyFromSeed(ParameterSet t, Slice const& seed)
{
    if (t != ParameterSet::UovIp || seed.size() != kSeedBytes)
        return std::nullopt;
    Blob raw(xrpl::detail::kUovIpCpkBytes);
    ExpandedSecretKey sk;
    if (!xrpl::detail::uovKeypairFromSeed(raw.data(), sk.data(), seed.data()))
        return std::nullopt;  // LCOV_EXCL_LINE pqov's keypair returns 0 for every input
    return makeKeyForm(t, makeSlice(raw));
}

std::optional<Blob>
sign(ParameterSet t, Slice const& seed, Slice const& msg)
{
    auto const sk = expandSecretKey(t, seed);
    if (!sk)
        return std::nullopt;
    return sign(*sk, msg);
}

std::shared_ptr<ExpandedSecretKey const>
expandSecretKey(ParameterSet t, Slice const& seed)
{
    if (t != ParameterSet::UovIp || seed.size() != kSeedBytes)
        return nullptr;
    auto sk = std::make_shared<ExpandedSecretKey>();
    if (!xrpl::detail::uovExpandSecretKey(sk->data(), seed.data()))
        return nullptr;  // LCOV_EXCL_LINE pqov's expand_sk returns 0 for every input
    return sk;
}

std::optional<Blob>
sign(ExpandedSecretKey const& sk, Slice const& msg)
{
    Blob sig(kSignatureBytes);
    if (!xrpl::detail::uovSign(sig.data(), sk.data(), msg))
        return std::nullopt;  // LCOV_EXCL_LINE pqov failure: no input is known to cause it
    return sig;
}

}  // namespace xrpl::uov
