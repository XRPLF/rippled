#include <xrpl/protocol/LatticeConfidential.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/Protocol.h>

#include <boost/thread/thread.hpp>

#include <lether.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace xrpl::lattice {

static_assert(kDegree == LETHER_D);
static_assert(kModulus == static_cast<std::uint64_t>(LETHER_Q));
static_assert(kCoefficientBits == LETHER_COEFF_BITS);
static_assert(kModulus < (std::uint64_t{1} << kCoefficientBits));
static_assert(kModulus > (std::uint64_t{1} << (kCoefficientBits - 1)));
static_assert(kKeyRank == LETHER_M);
static_assert(kRandomnessRank == LETHER_N);
static_assert(kMaxAdds == LETHER_T);
static_assert(kAmountBits == LETHER_K);
static_assert(kSendParts == LETHER_SEND_PARTS);
static_assert(kRefreshParts == LETHER_REFRESH_PARTS);
static_assert(kMaxProofBytes == LETHER_MAX_PROOF_BYTES);
static_assert(kConvertRandomnessBound == LETHER_CONVERT_BETA0);
static_assert(kConvertNoiseBound == LETHER_CONVERT_BETA1);
static_assert(kDegree * kCoefficientBits % 8 == 0);
static_assert(kPolyBytes == 352);
static_assert(kPublicKeyBytes == 8'800);
static_assert(kCiphertextBytes == 10'208);
static_assert(kLatticeMaxAdds == kMaxAdds);
static_assert(kLatticeMaxAmount == std::numeric_limits<std::uint32_t>::max());
static_assert(kAmountBits == 32);
static_assert(kLatticePublicKeyLength == kPublicKeyBytes);
static_assert(kLatticeMaxCiphertextLength == kCiphertextBytes);
static_assert(kLatticeMaxProofLength == kMaxProofBytes);

namespace {

// The library keeps the statement of each relation in memory of its own, so
// the calls of one relation must not run at the same time.
std::mutex gSendMutex;
std::mutex gRefreshMutex;
std::mutex gConvertBackMutex;
std::mutex gClawbackMutex;
std::mutex gRegisterMutex;

constexpr std::uint64_t kCoefficientMask = (std::uint64_t{1} << kCoefficientBits) - 1;

// Read one polynomial of kPolyBytes bytes; nothing when a coefficient is not
// below q.
std::optional<Poly>
unpack(std::uint8_t const* data)
{
    Poly out{};
    std::uint64_t acc = 0;
    std::size_t bits = 0;
    std::size_t next = 0;
    for (auto& coefficient : out)
    {
        while (bits < kCoefficientBits)
        {
            acc |= std::uint64_t{data[next++]} << bits;
            bits += 8;
        }
        coefficient = acc & kCoefficientMask;
        acc >>= kCoefficientBits;
        bits -= kCoefficientBits;
        if (coefficient >= kModulus)
            return std::nullopt;
    }
    return out;
}

// Write one polynomial as kPolyBytes bytes.
void
pack(Poly const& poly, std::uint8_t* out)
{
    std::uint64_t acc = 0;
    std::size_t bits = 0;
    for (auto const coefficient : poly)
    {
        acc |= coefficient << bits;
        bits += kCoefficientBits;
        while (bits >= 8)
        {
            *out++ = static_cast<std::uint8_t>(acc);
            acc >>= 8;
            bits -= 8;
        }
    }
}

// Read N polynomials; false when one is not reduced.
template <std::size_t N>
bool
unpackInto(std::array<Poly, N>& out, std::uint8_t const* data)
{
    for (std::size_t i = 0; i < N; ++i)
    {
        auto const poly = unpack(data + (i * kPolyBytes));
        if (!poly)
            return false;
        out[i] = *poly;
    }
    return true;
}

// Read count polynomials; false when one is not reduced.
bool
unpackInto(std::vector<Poly>& out, std::size_t count, std::uint8_t const* data)
{
    out.resize(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        auto const poly = unpack(data + (i * kPolyBytes));
        if (!poly)
            return false;
        out[i] = *poly;
    }
    return true;
}

// The coefficients of polynomials, one after another, as the library takes
// them.
class Flat
{
public:
    explicit Flat(std::size_t polys)
    {
        values_.reserve(polys * kDegree);
    }

    void
    append(Poly const& poly)
    {
        for (auto const c : poly)
            values_.push_back(static_cast<std::int64_t>(c));
    }

    template <std::size_t N>
    void
    append(std::array<Poly, N> const& polys)
    {
        for (auto const& p : polys)
            append(p);
    }

    void
    append(std::vector<Poly> const& polys)
    {
        for (auto const& p : polys)
            append(p);
    }

    [[nodiscard]] std::int64_t const*
    data() const
    {
        return values_.data();
    }

private:
    std::vector<std::int64_t> values_;
};

Poly
toPoly(std::int64_t const* values)
{
    Poly out{};
    for (std::size_t i = 0; i < kDegree; ++i)
        out[i] = static_cast<std::uint64_t>(values[i]);
    return out;
}

Poly
addPoly(Poly const& a, Poly const& b)
{
    Poly out{};
    for (std::size_t i = 0; i < kDegree; ++i)
    {
        auto const sum = a[i] + b[i];
        out[i] = sum >= kModulus ? sum - kModulus : sum;
    }
    return out;
}

// The absolute value of the centred representative of a coefficient in
// [0, q).
std::uint64_t
centredAbs(std::uint64_t coefficient)
{
    return coefficient > kModulus / 2 ? kModulus - coefficient : coefficient;
}

template <class Polys>
bool
withinBound(Polys const& polys, std::int64_t bound)
{
    return std::ranges::all_of(polys, [bound](Poly const& p) {
        return std::ranges::all_of(p, [bound](std::uint64_t c) {
            return centredAbs(c) <= static_cast<std::uint64_t>(bound);
        });
    });
}

// The stack of the thread each verify runs on. The library keeps its working
// values on the stack: one verify of the Send relation uses 1,933 KiB on
// arm64, more than a macOS secondary thread (512 KiB) or an xrpld coroutine
// (kCoroStackSize, 1.5 MiB) has.
constexpr std::size_t kVerifyStackBytes = 8 * 1024 * 1024;

// Run a verify on a thread with a stack of kVerifyStackBytes and wait for it.
template <class Verify>
bool
onVerifyStack(Verify const& verify)
{
    bool result = false;
    boost::thread::attributes attributes;
    attributes.set_stack_size(kVerifyStackBytes);
    boost::thread thread(attributes, [&result, &verify] { result = verify(); });
    thread.join();
    return result;
}

}  // namespace

std::optional<PublicKey>
decodePublicKey(Slice data)
{
    if (data.size() != kPublicKeyBytes)
        return std::nullopt;
    PublicKey key;
    if (!unpackInto(key.b, data.data()))
        return std::nullopt;
    return key;
}

std::optional<Ciphertext>
decodeCiphertext(Slice data)
{
    if (data.size() != kCiphertextBytes)
        return std::nullopt;
    Ciphertext ciphertext;
    if (!unpackInto(ciphertext.u, data.data()))
        return std::nullopt;
    auto const v = unpack(data.data() + (kKeyRank * kPolyBytes));
    if (!v)
        return std::nullopt;
    ciphertext.v = *v;
    return ciphertext;
}

std::optional<Encryption>
decodeEncryption(Slice data, std::size_t parts)
{
    if (parts == 0 || data.size() != (kKeyRank + parts) * kPolyBytes)
        return std::nullopt;
    Encryption encryption;
    if (!unpackInto(encryption.c, data.data()) ||
        !unpackInto(encryption.parts, parts, data.data() + (kKeyRank * kPolyBytes)))
        return std::nullopt;
    return encryption;
}

std::optional<Randomness>
decodeRandomness(Slice data, std::size_t parts)
{
    if (parts == 0 || data.size() != (kRandomnessRank + kKeyRank + parts) * kPolyBytes)
        return std::nullopt;
    Randomness randomness;
    if (!unpackInto(randomness.r, data.data()) ||
        !unpackInto(randomness.eu, data.data() + (kRandomnessRank * kPolyBytes)) ||
        !unpackInto(randomness.y, parts, data.data() + ((kRandomnessRank + kKeyRank) * kPolyBytes)))
        return std::nullopt;
    return randomness;
}

Buffer
encode(PublicKey const& key)
{
    Buffer out(kPublicKeyBytes);
    for (std::size_t i = 0; i < kRandomnessRank; ++i)
        pack(key.b[i], out.data() + (i * kPolyBytes));
    return out;
}

Buffer
encode(Ciphertext const& ciphertext)
{
    Buffer out(kCiphertextBytes);
    for (std::size_t i = 0; i < kKeyRank; ++i)
        pack(ciphertext.u[i], out.data() + (i * kPolyBytes));
    pack(ciphertext.v, out.data() + (kKeyRank * kPolyBytes));
    return out;
}

Buffer
encode(Encryption const& encryption)
{
    Buffer out((kKeyRank + encryption.parts.size()) * kPolyBytes);
    for (std::size_t i = 0; i < kKeyRank; ++i)
        pack(encryption.c[i], out.data() + (i * kPolyBytes));
    for (std::size_t i = 0; i < encryption.parts.size(); ++i)
        pack(encryption.parts[i], out.data() + ((kKeyRank + i) * kPolyBytes));
    return out;
}

Ciphertext
add(Ciphertext const& a, Ciphertext const& b)
{
    Ciphertext out;
    for (std::size_t i = 0; i < kKeyRank; ++i)
        out.u[i] = addPoly(a.u[i], b.u[i]);
    out.v = addPoly(a.v, b.v);
    return out;
}

Ciphertext
partOf(Encryption const& encryption, std::size_t part)
{
    return Ciphertext{.u = encryption.c, .v = encryption.parts.at(part)};
}

Ciphertext
zeroTransfer()
{
    return Ciphertext{};
}

Ciphertext
zeroBalance()
{
    Ciphertext out{};
    out.v.fill(static_cast<std::uint64_t>(lether_delta()) * kMaxAdds % kModulus);
    return out;
}

Poly
amountMessage(std::uint32_t amount)
{
    Poly out{};
    for (std::size_t j = 0; j < kAmountBits; ++j)
        out[j] = (amount >> j) & 1U;
    return out;
}

std::optional<Encryption>
encrypt(std::span<PublicKey const> keys, Poly const& message, Randomness const& randomness)
{
    if (keys.empty() || randomness.y.size() != keys.size())
        return std::nullopt;

    Flat flatKeys(keys.size() * kRandomnessRank);
    for (auto const& key : keys)
        flatKeys.append(key.b);
    Flat r(kRandomnessRank);
    r.append(randomness.r);
    Flat eu(kKeyRank);
    eu.append(randomness.eu);
    Flat y(randomness.y.size());
    y.append(randomness.y);
    Flat msg(1);
    msg.append(message);

    std::vector<std::int64_t> c(kKeyRank * kDegree);
    std::vector<std::int64_t> v(keys.size() * kDegree);
    lether_encrypt(
        flatKeys.data(),
        static_cast<unsigned int>(keys.size()),
        r.data(),
        eu.data(),
        y.data(),
        msg.data(),
        c.data(),
        v.data());

    Encryption out;
    for (std::size_t i = 0; i < kKeyRank; ++i)
        out.c[i] = toPoly(c.data() + (i * kDegree));
    out.parts.reserve(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i)
        out.parts.push_back(toPoly(v.data() + (i * kDegree)));
    return out;
}

std::optional<Encryption>
recomputeConvert(
    PublicKey const& holder,
    PublicKey const& issuer,
    std::uint32_t amount,
    Randomness const& randomness)
{
    if (randomness.y.size() != kConvertParts ||
        !withinBound(randomness.r, kConvertRandomnessBound) ||
        !withinBound(randomness.eu, kConvertRandomnessBound) ||
        !withinBound(randomness.y, kConvertNoiseBound))
        return std::nullopt;
    std::array<PublicKey, kConvertParts> const keys{holder, issuer};
    return encrypt(keys, amountMessage(amount), randomness);
}

bool
verifySend(
    Slice proof,
    uint256 const& context,
    PublicKey const& sender,
    PublicKey const& destination,
    PublicKey const& issuer,
    Ciphertext const& spending,
    Encryption const& send)
{
    if (send.parts.size() != kSendParts)
        return false;

    Flat key(kRandomnessRank);
    key.append(sender.b);
    Flat keys(kSendParts * kRandomnessRank);
    keys.append(sender.b);
    keys.append(destination.b);
    keys.append(issuer.b);
    Flat c(kKeyRank);
    c.append(send.c);
    Flat parts(kSendParts);
    parts.append(send.parts);
    Flat decU(kKeyRank);
    decU.append(spending.u);
    Flat decV(1);
    decV.append(spending.v);

    lether_statement const statement{
        .ctx = context.data(),
        .key = key.data(),
        .keys = keys.data(),
        .c = c.data(),
        .parts = parts.data(),
        .dec_u = decU.data(),
        .dec_v = decV.data(),
        .msg = nullptr};
    std::lock_guard const lock(gSendMutex);
    return onVerifyStack(
        [&] { return lether_send_verify(&statement, proof.data(), proof.size()) == 1; });
}

bool
verifyRefresh(
    Slice proof,
    uint256 const& context,
    PublicKey const& holder,
    PublicKey const& issuer,
    Ciphertext const& balance,
    Encryption const& refresh)
{
    if (refresh.parts.size() != kRefreshParts)
        return false;

    Flat key(kRandomnessRank);
    key.append(holder.b);
    Flat keys(kRefreshParts * kRandomnessRank);
    keys.append(holder.b);
    keys.append(issuer.b);
    Flat c(kKeyRank);
    c.append(refresh.c);
    Flat parts(kRefreshParts);
    parts.append(refresh.parts);
    Flat decU(kKeyRank);
    decU.append(balance.u);
    Flat decV(1);
    decV.append(balance.v);

    lether_statement const statement{
        .ctx = context.data(),
        .key = key.data(),
        .keys = keys.data(),
        .c = c.data(),
        .parts = parts.data(),
        .dec_u = decU.data(),
        .dec_v = decV.data(),
        .msg = nullptr};
    std::lock_guard const lock(gRefreshMutex);
    return onVerifyStack(
        [&] { return lether_refresh_verify(&statement, proof.data(), proof.size()) == 1; });
}

bool
verifyConvertBack(
    Slice proof,
    uint256 const& context,
    PublicKey const& holder,
    Ciphertext const& spending,
    std::uint32_t amount)
{
    Flat key(kRandomnessRank);
    key.append(holder.b);
    Flat decU(kKeyRank);
    decU.append(spending.u);
    Flat decV(1);
    decV.append(spending.v);
    Flat msg(1);
    msg.append(amountMessage(amount));

    lether_statement const statement{
        .ctx = context.data(),
        .key = key.data(),
        .keys = nullptr,
        .c = nullptr,
        .parts = nullptr,
        .dec_u = decU.data(),
        .dec_v = decV.data(),
        .msg = msg.data()};
    std::lock_guard const lock(gConvertBackMutex);
    return onVerifyStack(
        [&] { return lether_convertback_verify(&statement, proof.data(), proof.size()) == 1; });
}

bool
verifyClawback(
    Slice proof,
    uint256 const& context,
    PublicKey const& issuer,
    Ciphertext const& mirror,
    Poly const& message)
{
    Flat key(kRandomnessRank);
    key.append(issuer.b);
    Flat decU(kKeyRank);
    decU.append(mirror.u);
    Flat decV(1);
    decV.append(mirror.v);
    Flat msg(1);
    msg.append(message);

    lether_statement const statement{
        .ctx = context.data(),
        .key = key.data(),
        .keys = nullptr,
        .c = nullptr,
        .parts = nullptr,
        .dec_u = decU.data(),
        .dec_v = decV.data(),
        .msg = msg.data()};
    std::lock_guard const lock(gClawbackMutex);
    return onVerifyStack(
        [&] { return lether_clawback_verify(&statement, proof.data(), proof.size()) == 1; });
}

bool
verifyRegister(Slice proof, uint256 const& context, PublicKey const& key)
{
    Flat flatKey(kRandomnessRank);
    flatKey.append(key.b);

    lether_statement const statement{
        .ctx = context.data(),
        .key = flatKey.data(),
        .keys = nullptr,
        .c = nullptr,
        .parts = nullptr,
        .dec_u = nullptr,
        .dec_v = nullptr,
        .msg = nullptr};
    std::lock_guard const lock(gRegisterMutex);
    return onVerifyStack(
        [&] { return lether_register_verify(&statement, proof.data(), proof.size()) == 1; });
}

}  // namespace xrpl::lattice
