#include <test/jtx/LatticeConfidential.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/LatticeConfidential.h>

#include <boost/thread/thread.hpp>

#include <lether.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <stdexcept>
#include <vector>

namespace xrpl::test::jtx::lether {
namespace {

constexpr std::int64_t kQ = LETHER_Q;
constexpr std::size_t kD = LETHER_D;
constexpr std::size_t kM = LETHER_M;
constexpr std::size_t kN = LETHER_N;
constexpr std::int64_t kT = LETHER_T;

using Flat = std::vector<std::int64_t>;

std::int64_t
modq(__int128 x)
{
    __int128 r = x % kQ;
    if (r < 0)
        r += kQ;
    return static_cast<std::int64_t>(r);
}

std::int64_t
centre(std::int64_t x)
{
    auto const r = modq(x);
    return r > kQ / 2 ? r - kQ : r;
}

// round(a / b), halves away from zero, as rnd_div of the port's scripts.
std::int64_t
roundDiv(std::int64_t a, std::int64_t b)
{
    if (a >= 0)
        return ((2 * a) + b) / (2 * b);
    return -(((-2 * a) + b) / (2 * b));
}

std::int64_t
delta()
{
    return lether_delta();
}

// The message coefficient of a centred v - <u, s>: round(raw / DELTA)
// modulo 2t + 2. A coefficient above t + 1 centres to a negative raw.
std::int64_t
messageOf(std::int64_t raw)
{
    auto const m = roundDiv(raw, delta()) % ((2 * kT) + 2);
    return m < 0 ? m + (2 * kT) + 2 : m;
}

// round(q / (4t + 4)): the largest decryption noise.
std::int64_t
half()
{
    return roundDiv(kQ, (4 * kT) + 4);
}

void
append(Flat& out, lattice::Poly const& poly)
{
    for (auto const c : poly)
        out.push_back(static_cast<std::int64_t>(c));
}

template <std::size_t Count>
void
append(Flat& out, std::array<lattice::Poly, Count> const& polys)
{
    for (auto const& p : polys)
        append(out, p);
}

lattice::Poly
polyAt(Flat const& flat, std::size_t index)
{
    lattice::Poly out{};
    for (std::size_t i = 0; i < kD; ++i)
        out[i] = static_cast<std::uint64_t>(modq(flat[(index * kD) + i]));
    return out;
}

// v - <u, s>, each coefficient centred.
Flat
decryptRaw(Secret const& secret, lattice::Ciphertext const& ciphertext)
{
    std::array<__int128, kD> acc{};
    for (std::size_t i = 0; i < kD; ++i)
        acc[i] = ciphertext.v[i];
    for (std::size_t j = 0; j < kM; ++j)
    {
        for (std::size_t x = 0; x < kD; ++x)
        {
            if (secret.s[(j * kD) + x] == 0)
                continue;
            for (std::size_t y = 0; y < kD; ++y)
            {
                auto const z = x + y;
                auto const c = static_cast<__int128>(ciphertext.u[j][y]);
                if (z < kD)
                {
                    acc[z] -= c;
                }
                else
                {
                    acc[z - kD] += c;
                }
            }
        }
    }
    Flat out(kD);
    for (std::size_t i = 0; i < kD; ++i)
        out[i] = centre(modq(acc[i]));
    return out;
}

// The bits of elem in [0, bound) as the relations decompose it: length - 1
// low bits of elem, or of elem - beta, then a flag for elem >= beta, where
// beta = bound - 2^(length - 1).
void
decompose(Flat& out, std::size_t column, std::int64_t elem, std::int64_t bound, std::size_t length)
{
    auto const beta = bound - (std::int64_t{1} << (length - 1));
    bool const flag = elem >= beta;
    auto const rest = flag ? elem - beta : elem;
    for (std::size_t j = 0; j + 1 < length; ++j)
        out[((j * kD) + column)] = (rest >> j) & 1;
    out[((length - 1) * kD) + column] = flag ? 1 : 0;
}

// The decryption witness of a ciphertext: its message, the noise bits, the
// message bits and the bits of its balance value.
struct Decryption
{
    Flat message;
    Flat binH;
    Flat binM;
    Flat balance;
};

Decryption
decryptionWitness(Flat const& raw, lether_layout const& layout)
{
    Decryption out{
        .message = Flat(kD),
        .binH = Flat(layout.length_h * kD),
        .binM = Flat(layout.length_m * kD),
        .balance = Flat(kD)};
    auto const d = delta();
    auto const h = half();
    for (std::size_t i = 0; i < kD; ++i)
    {
        auto const m = messageOf(raw[i]);
        auto const noise = centre(raw[i] - (m * d));
        if (noise >= h || noise <= -h)
            Throw<std::runtime_error>("lattice test prover: decryption noise too large");
        out.message[i] = m;
        if (layout.length_h > 0)
            decompose(out.binH, i, noise + h, d, layout.length_h);
        if (layout.length_m > 0)
            decompose(out.binM, i, m, (2 * kT) + 1, layout.length_m);
    }
    std::int64_t value = 0;
    for (std::size_t j = 0; j < 32; ++j)
        value += (std::int64_t{1} << j) * (out.message[j] - kT);
    if (layout.length_m > 0)
    {
        if (value < 0 || value >= (std::int64_t{1} << 32))
            Throw<std::runtime_error>("lattice test prover: balance outside 32 bits");
        for (std::size_t j = 0; j < 32; ++j)
            out.balance[j] = (value >> j) & 1;
    }
    return out;
}

void
put(Flat& witness, std::size_t column, Flat const& values)
{
    std::memcpy(&witness[column * kD], values.data(), values.size() * sizeof(std::int64_t));
}

Flat
ternary(std::mt19937_64& rng, std::size_t polys)
{
    Flat out(polys * kD);
    for (auto& c : out)
        c = static_cast<std::int64_t>(rng() % 3) - 1;
    return out;
}

std::array<std::uint8_t, 32>
coins(std::mt19937_64& rng)
{
    std::array<std::uint8_t, 32> out{};
    for (auto& b : out)
        b = static_cast<std::uint8_t>(rng());
    return out;
}

// The provers keep up to a few MiB of working values on the stack.
template <class Prove>
Buffer
onBigStack(Prove const& prove)
{
    Buffer proof;
    boost::thread::attributes attributes;
    attributes.set_stack_size(32 * 1024 * 1024);
    boost::thread thread(attributes, [&proof, &prove] {
        std::vector<std::uint8_t> bytes(2 * LETHER_MAX_PROOF_BYTES);
        std::size_t len = 0;
        if (prove(bytes.data(), &len) == 1)
            proof = Buffer(bytes.data(), len);
    });
    thread.join();
    if (proof.empty())
        Throw<std::runtime_error>("lattice test prover: prove failed");
    return proof;
}

Flat
keyFlat(lattice::PublicKey const& key)
{
    Flat out;
    append(out, key.b);
    return out;
}

// One encryption of a message to keys: c, then one v per key.
struct Encrypted
{
    Flat r;
    Flat eu;
    Flat y;
    Flat c;
    Flat v;
};

Encrypted
encrypt(Flat const& keys, std::size_t parts, Flat const& message, std::mt19937_64& rng)
{
    Encrypted out{
        .r = ternary(rng, kN),
        .eu = ternary(rng, kM),
        .y = ternary(rng, parts),
        .c = Flat(kM * kD),
        .v = Flat(parts * kD)};
    lether_encrypt(
        keys.data(),
        static_cast<unsigned int>(parts),
        out.r.data(),
        out.eu.data(),
        out.y.data(),
        message.data(),
        out.c.data(),
        out.v.data());
    return out;
}

// The byte form of xrpl::lattice: each coefficient in kCoefficientBits bits,
// little-endian.
Buffer
pack(std::vector<lattice::Poly> const& polys)
{
    Buffer out(polys.size() * lattice::kPolyBytes);
    auto* data = out.data();
    for (auto const& poly : polys)
    {
        std::uint64_t acc = 0;
        std::size_t bits = 0;
        for (auto const coefficient : poly)
        {
            acc |= coefficient << bits;
            bits += lattice::kCoefficientBits;
            for (; bits >= 8; bits -= 8, acc >>= 8)
                *data++ = static_cast<std::uint8_t>(acc);
        }
    }
    return out;
}

// The byte form of polynomials of a flat list, from first for count.
Buffer
packPolys(Flat const& flat, std::size_t first, std::size_t count)
{
    std::vector<lattice::Poly> polys;
    for (std::size_t i = 0; i < count; ++i)
        polys.push_back(polyAt(flat, first + i));
    return pack(polys);
}

// c and one part: an encrypted amount field that carries c.
Buffer
packWithC(Flat const& c, Flat const& v, std::size_t part)
{
    lattice::Ciphertext ciphertext;
    for (std::size_t i = 0; i < kM; ++i)
        ciphertext.u[i] = polyAt(c, i);
    ciphertext.v = polyAt(v, part);
    return lattice::encode(ciphertext);
}

Flat
ciphertextU(lattice::Ciphertext const& ciphertext)
{
    Flat out;
    append(out, ciphertext.u);
    return out;
}

Flat
ciphertextV(lattice::Ciphertext const& ciphertext)
{
    Flat out;
    append(out, ciphertext.v);
    return out;
}

Flat
amountBits(std::uint32_t amount)
{
    Flat out(kD);
    for (std::size_t j = 0; j < 32; ++j)
        out[j] = (amount >> j) & 1U;
    return out;
}

}  // namespace

Secret
makeSecret(std::uint64_t seed, std::int64_t errorCoefficient)
{
    std::mt19937_64 rng(seed);
    Secret out;
    out.s.resize(kM * kD);
    out.e.resize(kN * kD);
    for (auto& c : out.s)
        c = static_cast<std::int64_t>(rng() & 1);
    for (auto& c : out.e)
        c = static_cast<std::int64_t>(rng() & 1);
    if (errorCoefficient != 0 && errorCoefficient != 1)
        out.e[0] = errorCoefficient;
    Flat pk(kN * kD);
    lether_public_key(out.s.data(), out.e.data(), pk.data());
    for (std::size_t i = 0; i < kN; ++i)
        out.key.b[i] = polyAt(pk, i);
    out.keyBytes = pack({out.key.b.begin(), out.key.b.end()});
    return out;
}

std::vector<std::int64_t>
decrypt(Secret const& secret, lattice::Ciphertext const& ciphertext)
{
    auto const raw = decryptRaw(secret, ciphertext);
    std::vector<std::int64_t> out(kD);
    for (std::size_t i = 0; i < kD; ++i)
        out[i] = messageOf(raw[i]);
    return out;
}

std::int64_t
balanceValue(Secret const& secret, lattice::Ciphertext const& ciphertext)
{
    auto const message = decrypt(secret, ciphertext);
    std::int64_t value = 0;
    for (std::size_t j = 0; j < 32; ++j)
        value += (std::int64_t{1} << j) * (message[j] - kT);
    return value;
}

std::int64_t
transferValue(Secret const& secret, lattice::Ciphertext const& ciphertext)
{
    auto const message = decrypt(secret, ciphertext);
    std::int64_t value = 0;
    for (std::size_t j = 0; j < 32; ++j)
        value += (std::int64_t{1} << j) * message[j];
    return value;
}

Buffer
proveRegister(Secret const& secret, uint256 const& context)
{
    auto const& layout = *lether_register_layout();
    Flat witness(layout.ncols * kD);
    put(witness, layout.sk_col, secret.s);
    put(witness, layout.sk_col + kM, secret.e);
    auto const key = keyFlat(secret.key);
    lether_statement statement{};
    statement.ctx = context.data();
    statement.key = key.data();
    std::mt19937_64 rng(context.data()[0]);
    auto const c = coins(rng);
    return onBigStack([&](std::uint8_t* proof, std::size_t* len) {
        return lether_register_prove(&statement, witness.data(), c.data(), proof, len);
    });
}

SendFields
proveSend(
    Secret const& sender,
    lattice::Ciphertext const& spending,
    lattice::PublicKey const& destination,
    lattice::PublicKey const& issuer,
    std::uint32_t amount,
    uint256 const& context,
    std::uint64_t seed)
{
    std::mt19937_64 rng(seed);
    auto const& layout = *lether_send_layout();
    Flat keys;
    append(keys, sender.key.b);
    append(keys, destination.b);
    append(keys, issuer.b);
    auto const mp = amountBits(amount);
    auto enc = encrypt(keys, lattice::kSendParts, mp, rng);
    // The sender's part encrypts -m.
    for (std::size_t i = 0; i < kD; ++i)
        enc.v[i] =
            modq(static_cast<__int128>(enc.v[i]) - (2 * static_cast<__int128>(delta()) * mp[i]));

    lattice::Ciphertext part0;
    for (std::size_t j = 0; j < kM; ++j)
        part0.u[j] = polyAt(enc.c, j);
    part0.v = polyAt(enc.v, 0);
    auto const after = lattice::add(spending, part0);
    auto const dec = decryptionWitness(decryptRaw(sender, after), layout);

    Flat witness(layout.ncols * kD);
    put(witness, 0, enc.r);
    put(witness, layout.sk_col, sender.s);
    put(witness, layout.mp_col, mp);
    put(witness, layout.binh_col, dec.binH);
    put(witness, layout.binm_col, dec.binM);
    put(witness, layout.bal_col, dec.balance);

    auto const senderKey = keyFlat(sender.key);
    auto const decU = ciphertextU(spending);
    auto const decV = ciphertextV(spending);
    lether_statement statement{};
    statement.ctx = context.data();
    statement.key = senderKey.data();
    statement.keys = keys.data();
    statement.c = enc.c.data();
    statement.parts = enc.v.data();
    statement.dec_u = decU.data();
    statement.dec_v = decV.data();
    auto const c = coins(rng);
    auto proof = onBigStack([&](std::uint8_t* out, std::size_t* len) {
        return lether_send_prove(&statement, witness.data(), c.data(), out, len);
    });
    return SendFields{
        .sender = packWithC(enc.c, enc.v, 0),
        .destination = packPolys(enc.v, 1, 1),
        .issuer = packPolys(enc.v, 2, 1),
        .proof = std::move(proof)};
}

RefreshFields
proveRefresh(
    Secret const& holder,
    lattice::Ciphertext const& balance,
    lattice::PublicKey const& issuer,
    uint256 const& context,
    std::uint64_t seed)
{
    std::mt19937_64 rng(seed);
    auto const& layout = *lether_refresh_layout();
    auto const dec = decryptionWitness(decryptRaw(holder, balance), layout);
    Flat keys;
    append(keys, holder.key.b);
    append(keys, issuer.b);
    // A balance message: the value's bits plus t on every coefficient.
    Flat message(kD);
    for (std::size_t i = 0; i < kD; ++i)
        message[i] = dec.balance[i] + kT;
    auto const enc = encrypt(keys, lattice::kRefreshParts, message, rng);

    Flat witness(layout.ncols * kD);
    put(witness, 0, enc.r);
    put(witness, layout.sk_col, holder.s);
    put(witness, layout.binh_col, dec.binH);
    put(witness, layout.binm_col, dec.binM);
    put(witness, layout.bal_col, dec.balance);

    auto const holderKey = keyFlat(holder.key);
    auto const decU = ciphertextU(balance);
    auto const decV = ciphertextV(balance);
    lether_statement statement{};
    statement.ctx = context.data();
    statement.key = holderKey.data();
    statement.keys = keys.data();
    statement.c = enc.c.data();
    statement.parts = enc.v.data();
    statement.dec_u = decU.data();
    statement.dec_v = decV.data();
    auto const c = coins(rng);
    auto proof = onBigStack([&](std::uint8_t* out, std::size_t* len) {
        return lether_refresh_prove(&statement, witness.data(), c.data(), out, len);
    });
    return RefreshFields{
        .holder = packWithC(enc.c, enc.v, 0),
        .issuer = packPolys(enc.v, 1, 1),
        .proof = std::move(proof)};
}

BalanceEncryption
encryptBalance(
    lattice::PublicKey const& holder,
    lattice::PublicKey const& issuer,
    std::uint32_t amount,
    std::uint64_t seed)
{
    std::mt19937_64 rng(seed);
    Flat keys;
    append(keys, holder.b);
    append(keys, issuer.b);
    // A balance message: the amount's bits plus t on every coefficient.
    Flat message(kD, kT);
    for (std::size_t i = 0; i < lattice::kAmountBits; ++i)
        message[i] += (amount >> i) & 1;
    auto const enc = encrypt(keys, lattice::kRefreshParts, message, rng);

    // One signed byte a coefficient.
    auto const bytes = [](Flat const& flat) {
        Buffer out(flat.size());
        for (std::size_t i = 0; i < flat.size(); ++i)
            out.data()[i] = static_cast<std::uint8_t>(flat[i]);
        return out;
    };
    return BalanceEncryption{
        .holder = packWithC(enc.c, enc.v, 0),
        .issuer = packPolys(enc.v, 1, 1),
        .r = bytes(enc.r),
        .eu = bytes(enc.eu),
        .y = bytes(enc.y)};
}

Buffer
proveConvertBack(
    Secret const& holder,
    lattice::Ciphertext const& spending,
    std::uint32_t amount,
    uint256 const& context,
    std::uint64_t seed)
{
    std::mt19937_64 rng(seed);
    auto const& layout = *lether_convertback_layout();
    auto const message = lattice::amountMessage(amount);
    auto const after = lattice::subtract(spending, lattice::trivial(message));
    auto const dec = decryptionWitness(decryptRaw(holder, after), layout);

    Flat witness(layout.ncols * kD);
    put(witness, layout.sk_col, holder.s);
    put(witness, layout.binh_col, dec.binH);
    put(witness, layout.binm_col, dec.binM);
    put(witness, layout.bal_col, dec.balance);

    auto const holderKey = keyFlat(holder.key);
    auto const decU = ciphertextU(spending);
    auto const decV = ciphertextV(spending);
    auto const msg = amountBits(amount);
    lether_statement statement{};
    statement.ctx = context.data();
    statement.key = holderKey.data();
    statement.dec_u = decU.data();
    statement.dec_v = decV.data();
    statement.msg = msg.data();
    auto const c = coins(rng);
    return onBigStack([&](std::uint8_t* out, std::size_t* len) {
        return lether_convertback_prove(&statement, witness.data(), c.data(), out, len);
    });
}

Buffer
proveClawback(
    Secret const& issuer,
    lattice::Ciphertext const& mirror,
    uint256 const& context,
    std::uint64_t seed)
{
    std::mt19937_64 rng(seed);
    auto const& layout = *lether_clawback_layout();
    auto const dec = decryptionWitness(decryptRaw(issuer, mirror), layout);

    Flat witness(layout.ncols * kD);
    put(witness, layout.sk_col, issuer.s);
    put(witness, layout.binh_col, dec.binH);

    auto const issuerKey = keyFlat(issuer.key);
    auto const decU = ciphertextU(mirror);
    auto const decV = ciphertextV(mirror);
    lether_statement statement{};
    statement.ctx = context.data();
    statement.key = issuerKey.data();
    statement.dec_u = decU.data();
    statement.dec_v = decV.data();
    statement.msg = dec.message.data();
    auto const c = coins(rng);
    auto const proof = onBigStack([&](std::uint8_t* out, std::size_t* len) {
        return lether_clawback_prove(&statement, witness.data(), c.data(), out, len);
    });
    Buffer field(proof.size() + kD);
    std::memcpy(field.data(), proof.data(), proof.size());
    for (std::size_t i = 0; i < kD; ++i)
        field.data()[proof.size() + i] = static_cast<std::uint8_t>(dec.message[i]);
    return field;
}

}  // namespace xrpl::test::jtx::lether
