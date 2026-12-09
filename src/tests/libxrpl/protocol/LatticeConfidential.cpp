#include <xrpl/protocol/LatticeConfidential.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>

#include <boost/thread/thread.hpp>

#include <gtest/gtest.h>
#include <protocol/LatticeConfidentialVectors.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::lattice {
namespace {

// DELTA = round(q / (2t + 2)).
constexpr std::uint64_t kDelta = 183'251'937'978;

using Bytes = std::vector<std::uint8_t>;

Slice
slice(Bytes const& bytes)
{
    return {bytes.data(), bytes.size()};
}

Bytes
bytesOf(Buffer const& buffer)
{
    return {buffer.data(), buffer.data() + buffer.size()};
}

Bytes
bytesOf(Slice slice)
{
    return {slice.begin(), slice.end()};
}

// Read one polynomial bit by bit, apart from the wrapper's own reader.
Poly
readPoly(Slice data)
{
    Poly out{};
    for (std::size_t bit = 0; bit < kDegree * kCoefficientBits; ++bit)
    {
        if (((data[bit / 8] >> (bit % 8)) & 1U) != 0)
            out[bit / kCoefficientBits] |= std::uint64_t{1} << (bit % kCoefficientBits);
    }
    return out;
}

// Write one coefficient bit by bit into a polynomial's bytes.
void
writeCoefficient(std::uint8_t* poly, std::size_t index, std::uint64_t value)
{
    for (std::size_t b = 0; b < kCoefficientBits; ++b)
    {
        auto const bit = (index * kCoefficientBits) + b;
        auto const mask = static_cast<std::uint8_t>(1U << (bit % 8));
        if (((value >> b) & 1U) != 0)
        {
            poly[bit / 8] |= mask;
        }
        else
        {
            poly[bit / 8] &= static_cast<std::uint8_t>(~mask);
        }
    }
}

// Reads the parts of a test vector in order.
class Reader
{
public:
    explicit Reader(std::string_view base64) : bytes_(base64Decode(base64))
    {
    }

    Slice
    take(std::size_t size)
    {
        if (offset_ + size > bytes_.size())
            throw std::out_of_range("test vector too short");
        Slice const out(bytes_.data() + offset_, size);
        offset_ += size;
        return out;
    }

    PublicKey
    key()
    {
        return decodePublicKey(take(kPublicKeyBytes)).value();
    }

    Ciphertext
    ciphertext()
    {
        return decodeCiphertext(take(kCiphertextBytes)).value();
    }

    Encryption
    encryption(std::size_t parts)
    {
        return decodeEncryption(take((kKeyRank + parts) * kPolyBytes), parts).value();
    }

    Poly
    poly()
    {
        return readPoly(take(kPolyBytes));
    }

    std::uint32_t
    amount()
    {
        auto const s = take(4);
        return static_cast<std::uint32_t>(s[0]) | (static_cast<std::uint32_t>(s[1]) << 8) |
            (static_cast<std::uint32_t>(s[2]) << 16) | (static_cast<std::uint32_t>(s[3]) << 24);
    }

    // The rest of the vector.
    Bytes
    rest()
    {
        return bytesOf(take(bytes_.size() - offset_));
    }

private:
    std::string bytes_;
    std::size_t offset_ = 0;
};

// The context hash every vector's proof was made for: the bytes 0xC2 ^ i.
uint256
context()
{
    uint256 out;
    for (std::size_t i = 0; i < uint256::kBytes; ++i)
        out.data()[i] = static_cast<std::uint8_t>(0xC2 ^ i);
    return out;
}

uint256
otherContext()
{
    auto out = context();
    out.data()[31] ^= 0x01;
    return out;
}

void
bump(std::uint64_t& coefficient, std::uint64_t by = 1)
{
    coefficient = (coefficient + by) % kModulus;
}

// Each proof that is not the honest one, as the port's selftest makes them:
// a byte flipped at each of seven places, one byte less, one byte more,
// empty, over the maximum, padded to the maximum, all 0x00 and all 0xFF.
void
expectBadProofsRefused(Bytes const& proof, std::function<bool(Slice)> const& verify)
{
    for (std::size_t k = 1; k < 8; ++k)
    {
        auto flipped = proof;
        flipped[proof.size() * k / 8] ^= 0x10;
        EXPECT_FALSE(verify(slice(flipped))) << "flipped byte " << proof.size() * k / 8;
    }
    EXPECT_FALSE(verify(Slice(proof.data(), proof.size() - 1))) << "one byte less";
    auto longer = proof;
    longer.push_back(0);
    EXPECT_FALSE(verify(slice(longer))) << "one byte more";
    EXPECT_FALSE(verify(Slice{})) << "empty";
    auto oversize = proof;
    oversize.resize(kMaxProofBytes + 1, 0x55);
    EXPECT_FALSE(verify(slice(oversize))) << "over the maximum";
    auto maximum = proof;
    maximum.resize(kMaxProofBytes, 0x55);
    EXPECT_FALSE(verify(slice(maximum))) << "padded to the maximum";
    EXPECT_FALSE(verify(slice(Bytes(proof.size(), 0x00)))) << "all 0x00";
    EXPECT_FALSE(verify(slice(Bytes(proof.size(), 0xFF)))) << "all 0xFF";
}

struct SendCase
{
    PublicKey sender;
    PublicKey destination;
    PublicKey issuer;
    Ciphertext spending;
    Encryption send;
    Bytes proof;
};

SendCase
loadSend()
{
    Reader r(test::kSendVector);
    auto sender = r.key();
    auto destination = r.key();
    auto issuer = r.key();
    auto spending = r.ciphertext();
    auto send = r.encryption(kSendParts);
    return {
        .sender = sender,
        .destination = destination,
        .issuer = issuer,
        .spending = spending,
        .send = send,
        .proof = r.rest()};
}

bool
check(SendCase const& c, Slice proof, uint256 const& ctx)
{
    return verifySend(proof, ctx, c.sender, c.destination, c.issuer, c.spending, c.send);
}

struct RefreshCase
{
    PublicKey holder;
    PublicKey issuer;
    Ciphertext balance;
    Encryption refresh;
    Bytes proof;
};

RefreshCase
loadRefresh()
{
    Reader r(test::kRefreshVector);
    auto holder = r.key();
    auto issuer = r.key();
    auto balance = r.ciphertext();
    auto refresh = r.encryption(kRefreshParts);
    return {
        .holder = holder,
        .issuer = issuer,
        .balance = balance,
        .refresh = refresh,
        .proof = r.rest()};
}

bool
check(RefreshCase const& c, Slice proof, uint256 const& ctx)
{
    return verifyRefresh(proof, ctx, c.holder, c.issuer, c.balance, c.refresh);
}

struct ConvertBackCase
{
    PublicKey holder;
    Ciphertext spending;
    std::uint32_t amount;
    Bytes proof;
};

ConvertBackCase
loadConvertBack()
{
    Reader r(test::kConvertBackVector);
    auto holder = r.key();
    auto spending = r.ciphertext();
    auto const amount = r.amount();
    return {.holder = holder, .spending = spending, .amount = amount, .proof = r.rest()};
}

bool
check(ConvertBackCase const& c, Slice proof, uint256 const& ctx)
{
    return verifyConvertBack(proof, ctx, c.holder, c.spending, c.amount);
}

struct ClawbackCase
{
    PublicKey issuer;
    Ciphertext mirror;
    Poly message;
    Bytes proof;
};

ClawbackCase
loadClawback()
{
    Reader r(test::kClawbackVector);
    auto issuer = r.key();
    auto mirror = r.ciphertext();
    auto const message = r.poly();
    return {.issuer = issuer, .mirror = mirror, .message = message, .proof = r.rest()};
}

bool
check(ClawbackCase const& c, Slice proof, uint256 const& ctx)
{
    return verifyClawback(proof, ctx, c.issuer, c.mirror, c.message);
}

struct RegisterCase
{
    PublicKey key;
    Bytes proof;
};

RegisterCase
loadRegister()
{
    Reader r(test::kRegisterVector);
    auto key = r.key();
    return {.key = key, .proof = r.rest()};
}

bool
check(RegisterCase const& c, Slice proof, uint256 const& ctx)
{
    return verifyRegister(proof, ctx, c.key);
}

// Change one field of the honest statement and expect the honest proof to
// fail.
template <class Case, class Change>
void
expectRefusedWith(Case const& honest, Change change, char const* what)
{
    auto changed = honest;
    change(changed);
    EXPECT_FALSE(check(changed, slice(honest.proof), context())) << what;
}

// The honest proof holds for its context and no other, and every bad proof
// is refused.
template <class Case>
void
expectProofChecks(Case const& c)
{
    EXPECT_TRUE(check(c, slice(c.proof), context()));
    EXPECT_FALSE(check(c, slice(c.proof), otherContext())) << "another context";
    expectBadProofsRefused(c.proof, [&c](Slice proof) { return check(c, proof, context()); });
}

}  // namespace

TEST(LatticeConfidential, send_accepts_the_honest_proof_and_refuses_the_rest)
{
    auto const c = loadSend();
    expectProofChecks(c);
    expectRefusedWith(c, [](SendCase& x) { bump(x.sender.b[0][7]); }, "another sender key");
    expectRefusedWith(
        c, [](SendCase& x) { bump(x.destination.b[0][7]); }, "another destination key");
    expectRefusedWith(c, [](SendCase& x) { bump(x.issuer.b[0][7]); }, "another issuer key");
    expectRefusedWith(c, [](SendCase& x) { bump(x.spending.u[3][0]); }, "another spending u");
    expectRefusedWith(c, [](SendCase& x) { bump(x.spending.v[0], kDelta); }, "another spending v");
    expectRefusedWith(c, [](SendCase& x) { bump(x.send.c[0][9]); }, "another c");
    for (std::size_t part = 0; part < kSendParts; ++part)
    {
        SCOPED_TRACE(part);
        expectRefusedWith(c, [part](SendCase& x) { bump(x.send.parts[part][5]); }, "another part");
    }
    auto swapped = c;
    std::swap(swapped.destination, swapped.issuer);
    EXPECT_FALSE(check(swapped, slice(c.proof), context())) << "destination and issuer swapped";
    auto missing = c;
    missing.send.parts.pop_back();
    EXPECT_FALSE(check(missing, slice(c.proof), context())) << "two parts";
}

TEST(LatticeConfidential, refresh_accepts_the_honest_proof_and_refuses_the_rest)
{
    auto const c = loadRefresh();
    expectProofChecks(c);
    expectRefusedWith(c, [](RefreshCase& x) { bump(x.holder.b[0][7]); }, "another holder key");
    expectRefusedWith(c, [](RefreshCase& x) { bump(x.issuer.b[0][7]); }, "another issuer key");
    expectRefusedWith(c, [](RefreshCase& x) { bump(x.balance.u[3][0]); }, "another balance u");
    expectRefusedWith(c, [](RefreshCase& x) { bump(x.balance.v[0], kDelta); }, "another balance v");
    expectRefusedWith(c, [](RefreshCase& x) { bump(x.refresh.c[0][9]); }, "another c");
    for (std::size_t part = 0; part < kRefreshParts; ++part)
    {
        SCOPED_TRACE(part);
        expectRefusedWith(
            c, [part](RefreshCase& x) { bump(x.refresh.parts[part][5]); }, "another part");
    }
    auto extra = c;
    extra.refresh.parts.push_back(extra.refresh.parts.back());
    EXPECT_FALSE(check(extra, slice(c.proof), context())) << "three parts";
}

TEST(LatticeConfidential, convert_back_accepts_the_honest_proof_and_refuses_the_rest)
{
    auto const c = loadConvertBack();
    expectProofChecks(c);
    expectRefusedWith(c, [](ConvertBackCase& x) { bump(x.holder.b[0][7]); }, "another holder key");
    expectRefusedWith(
        c, [](ConvertBackCase& x) { bump(x.spending.u[3][0]); }, "another spending u");
    expectRefusedWith(
        c, [](ConvertBackCase& x) { bump(x.spending.v[0], kDelta); }, "another spending v");
    expectRefusedWith(c, [](ConvertBackCase& x) { x.amount ^= 1U; }, "another amount");
    expectRefusedWith(c, [](ConvertBackCase& x) { x.amount += 1U; }, "the amount plus one");
}

TEST(LatticeConfidential, clawback_accepts_the_honest_proof_and_refuses_the_rest)
{
    auto const c = loadClawback();
    expectProofChecks(c);
    expectRefusedWith(c, [](ClawbackCase& x) { bump(x.issuer.b[0][7]); }, "another issuer key");
    expectRefusedWith(c, [](ClawbackCase& x) { bump(x.mirror.u[3][0]); }, "another mirror u");
    expectRefusedWith(c, [](ClawbackCase& x) { bump(x.mirror.v[0], kDelta); }, "another mirror v");
    expectRefusedWith(c, [](ClawbackCase& x) { bump(x.message[0]); }, "another message");
}

TEST(LatticeConfidential, register_accepts_the_honest_proof_and_refuses_the_rest)
{
    auto const c = loadRegister();
    expectProofChecks(c);
    expectRefusedWith(c, [](RegisterCase& x) { bump(x.key.b[0][7]); }, "another key");
    expectRefusedWith(
        c, [](RegisterCase& x) { bump(x.key.b[24][63]); }, "another last coefficient");
}

TEST(LatticeConfidential, register_refuses_a_key_with_a_large_error)
{
    for (auto const vector :
         {test::kRegisterSmallKeyErrorVector, test::kRegisterLargeKeyErrorVector})
    {
        Reader r(vector);
        auto const key = r.key();
        auto const proof = r.rest();
        EXPECT_FALSE(verifyRegister(slice(proof), context(), key))
            << (vector == test::kRegisterSmallKeyErrorVector ? "small" : "large");
    }
}

TEST(LatticeConfidential, encode_and_decode_round_trip)
{
    Reader r(test::kSendVector);
    auto const keyBytes = r.take(kPublicKeyBytes);
    auto const key = decodePublicKey(keyBytes);
    ASSERT_TRUE(key.has_value());
    for (std::size_t i = 0; i < kRandomnessRank; ++i)
        EXPECT_EQ(key->b[i], readPoly(keyBytes.substr(i * kPolyBytes, kPolyBytes))) << i;

    r.take(2 * kPublicKeyBytes);
    auto const ciphertextBytes = r.take(kCiphertextBytes);
    auto const ciphertext = decodeCiphertext(ciphertextBytes);
    ASSERT_TRUE(ciphertext.has_value());
    EXPECT_EQ(bytesOf(encode(*ciphertext)), bytesOf(ciphertextBytes));
    EXPECT_EQ(ciphertext->v, readPoly(ciphertextBytes.substr(kKeyRank * kPolyBytes, kPolyBytes)));

    auto const encryptionBytes = r.take((kKeyRank + kSendParts) * kPolyBytes);
    auto const encryption = decodeEncryption(encryptionBytes, kSendParts);
    ASSERT_TRUE(encryption.has_value());
    EXPECT_EQ(
        encryption->parts[kSendParts - 1],
        readPoly(encryptionBytes.substr((kKeyRank + kSendParts - 1) * kPolyBytes, kPolyBytes)));
    EXPECT_FALSE(decodeEncryption(encryptionBytes, kSendParts - 1).has_value());
    EXPECT_FALSE(decodeEncryption(encryptionBytes, kSendParts + 1).has_value());
    EXPECT_FALSE(decodeEncryption(Slice{}, 0).has_value());

    auto const part = partOf(*encryption, 1);
    EXPECT_EQ(part.u, encryption->c);
    EXPECT_EQ(part.v, encryption->parts[1]);
}

TEST(LatticeConfidential, decode_refuses_a_wrong_size_or_an_unreduced_coefficient)
{
    Bytes const key(kPublicKeyBytes, 0);
    EXPECT_TRUE(decodePublicKey(slice(key)).has_value());
    EXPECT_FALSE(decodePublicKey(Slice(key.data(), key.size() - 1)).has_value());
    auto longer = key;
    longer.push_back(0);
    EXPECT_FALSE(decodePublicKey(slice(longer)).has_value());

    // q - 1 is the largest coefficient and q the smallest one refused, in
    // the first and the last coefficient of the first and the last
    // polynomial.
    for (std::size_t const offset : {std::size_t{0}, kPublicKeyBytes - kPolyBytes})
    {
        for (std::size_t const index : {std::size_t{0}, kDegree - 1})
        {
            SCOPED_TRACE(offset + index);
            auto bytes = key;
            writeCoefficient(bytes.data() + offset, index, kModulus - 1);
            auto const decoded = decodePublicKey(slice(bytes));
            ASSERT_TRUE(decoded.has_value());
            EXPECT_EQ(decoded->b[offset / kPolyBytes][index], kModulus - 1);
            writeCoefficient(bytes.data() + offset, index, kModulus);
            EXPECT_FALSE(decodePublicKey(slice(bytes)).has_value());
            writeCoefficient(
                bytes.data() + offset, index, (std::uint64_t{1} << kCoefficientBits) - 1);
            EXPECT_FALSE(decodePublicKey(slice(bytes)).has_value());
        }
    }

    Bytes ciphertext(kCiphertextBytes, 0);
    EXPECT_TRUE(decodeCiphertext(slice(ciphertext)).has_value());
    EXPECT_FALSE(decodeCiphertext(Slice(ciphertext.data(), ciphertext.size() - 1)).has_value());
    writeCoefficient(ciphertext.data() + (kKeyRank * kPolyBytes), kDegree - 1, kModulus);
    EXPECT_FALSE(decodeCiphertext(slice(ciphertext)).has_value()) << "an unreduced v";
}

TEST(LatticeConfidential, add_is_modulo_q)
{
    auto const c = loadSend();
    EXPECT_EQ(bytesOf(encode(add(c.spending, zeroTransfer()))), bytesOf(encode(c.spending)));
    EXPECT_EQ(bytesOf(encode(add(zeroTransfer(), c.spending))), bytesOf(encode(c.spending)));

    auto const sum = add(c.spending, partOf(c.send, 0));
    EXPECT_EQ(bytesOf(encode(sum)), bytesOf(encode(add(partOf(c.send, 0), c.spending))));
    for (std::size_t i = 0; i < kKeyRank; ++i)
    {
        for (std::size_t j = 0; j < kDegree; ++j)
            ASSERT_EQ(sum.u[i][j], (c.spending.u[i][j] + c.send.c[i][j]) % kModulus);
    }
    for (std::size_t j = 0; j < kDegree; ++j)
        ASSERT_EQ(sum.v[j], (c.spending.v[j] + c.send.parts[0][j]) % kModulus);

    Ciphertext top{};
    top.u[0][0] = kModulus - 1;
    top.v[63] = kModulus - 1;
    Ciphertext one{};
    one.u[0][0] = 1;
    one.v[63] = 2;
    auto const wrapped = add(top, one);
    EXPECT_EQ(wrapped.u[0][0], 0U);
    EXPECT_EQ(wrapped.v[63], 1U);
}

TEST(LatticeConfidential, subtract_undoes_add_modulo_q)
{
    auto const c = loadSend();
    auto const part = partOf(c.send, 0);
    EXPECT_EQ(bytesOf(encode(add(subtract(c.spending, part), part))), bytesOf(encode(c.spending)));
    EXPECT_EQ(bytesOf(encode(subtract(add(c.spending, part), part))), bytesOf(encode(c.spending)));

    Ciphertext one{};
    one.u[27][63] = 1;
    one.v[0] = 5;
    auto const below = subtract(zeroTransfer(), one);
    EXPECT_EQ(below.u[27][63], 8'796'093'022'932U);
    EXPECT_EQ(below.v[0], 8'796'093'022'928U);
    EXPECT_EQ(below.u[0][0], 0U);
}

TEST(LatticeConfidential, trivial_is_delta_times_the_message)
{
    Poly message{};
    message[0] = 1;
    message[5] = 46;
    message[63] = kModulus - 1;
    auto const ciphertext = trivial(message);
    for (std::size_t i = 0; i < kKeyRank; ++i)
        EXPECT_EQ(ciphertext.u[i], Poly{});
    Poly expected{};
    expected[0] = 183'251'937'978;
    expected[5] = 8'429'589'146'988;   // 46 DELTA
    expected[63] = 8'612'841'084'955;  // q - DELTA
    EXPECT_EQ(ciphertext.v, expected);

    // With u = 0 every secret key decrypts to round(v / DELTA) = m.
    EXPECT_EQ(bytesOf(encode(trivial(Poly{}))), bytesOf(encode(zeroTransfer())));
    Poly levelled{};
    levelled.fill(kMaxAdds);
    EXPECT_EQ(bytesOf(encode(trivial(levelled))), bytesOf(encode(zeroBalance())));
}

TEST(LatticeConfidential, decode_message_takes_one_byte_a_coefficient_up_to_2t)
{
    Bytes bytes(kMessageBytes, 0);
    bytes[0] = 46;
    bytes[63] = 46;
    auto const message = decodeMessage(slice(bytes));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ((*message)[0], 46U);
    EXPECT_EQ((*message)[63], 46U);
    EXPECT_EQ((*message)[1], 0U);

    EXPECT_FALSE(decodeMessage(Slice(bytes.data(), 63)).has_value()) << "63 bytes";
    auto longer = bytes;
    longer.push_back(0);
    EXPECT_FALSE(decodeMessage(slice(longer)).has_value()) << "65 bytes";
    for (std::size_t const index : {std::size_t{0}, std::size_t{63}})
    {
        auto over = bytes;
        over[index] = 47;
        EXPECT_FALSE(decodeMessage(slice(over)).has_value()) << "2t + 1 at " << index;
    }
}

TEST(LatticeConfidential, message_value_at_its_extremes)
{
    Poly zero{};
    zero.fill(23);
    EXPECT_EQ(messageValue(zero), 0);

    Poly low{};
    EXPECT_EQ(messageValue(low), -98'784'247'785);  // -23 * (2^32 - 1)
    Poly high{};
    high.fill(46);
    EXPECT_EQ(messageValue(high), 98'784'247'785);

    // Coefficients from 32 on carry no value.
    auto upper = zero;
    upper[32] = 46;
    upper[63] = 0;
    EXPECT_EQ(messageValue(upper), 0);

    auto top = zero;
    top[31] = 24;
    EXPECT_EQ(messageValue(top), 2'147'483'648);
    auto bottom = zero;
    bottom[0] = 22;
    EXPECT_EQ(messageValue(bottom), -1);

    // A coefficient over 2t, in the value part or after it.
    for (std::size_t const index : {0, 63})
    {
        auto over = zero;
        over[index] = 47;
        EXPECT_FALSE(messageValue(over).has_value()) << "2t + 1 at " << index;
    }
}

TEST(LatticeConfidential, trivial_zeros)
{
    auto const transfer = zeroTransfer();
    auto const balance = zeroBalance();
    for (std::size_t i = 0; i < kKeyRank; ++i)
    {
        EXPECT_EQ(transfer.u[i], Poly{});
        EXPECT_EQ(balance.u[i], Poly{});
    }
    Poly levelled{};
    levelled.fill(kDelta * kMaxAdds);
    EXPECT_EQ(transfer.v, Poly{});
    EXPECT_EQ(balance.v, levelled);
}

TEST(LatticeConfidential, amount_message_holds_the_bits)
{
    EXPECT_EQ(amountMessage(0), Poly{});
    Poly five{};
    five[0] = 1;
    five[2] = 1;
    EXPECT_EQ(amountMessage(5), five);
    Poly top{};
    top[31] = 1;
    EXPECT_EQ(amountMessage(0x8000'0000U), top);
    Poly all{};
    for (std::size_t j = 0; j < kAmountBits; ++j)
        all[j] = 1;
    EXPECT_EQ(amountMessage(0xFFFF'FFFFU), all);
}

TEST(LatticeConfidential, verifies_run_from_several_threads)
{
    auto const send = loadSend();
    auto const refresh = loadRefresh();
    auto const convertBack = loadConvertBack();
    auto const clawback = loadClawback();
    auto const registration = loadRegister();

    std::atomic<int> accepted{0};
    std::atomic<int> refused{0};
    auto const count = [&](bool ok) {
        if (ok)
        {
            ++accepted;
        }
        else
        {
            ++refused;
        }
    };
    auto const ctx = context();

    // Two threads per relation, so calls of one relation and of different
    // relations both overlap. Each has a stack of 256 KiB, less than a verify
    // uses, so a verify that ran on its caller's stack would overflow it.
    boost::thread::attributes attributes;
    attributes.set_stack_size(256 * 1024);
    std::vector<std::unique_ptr<boost::thread>> threads;
    auto const start = [&](auto run) {
        threads.push_back(std::make_unique<boost::thread>(attributes, run));
    };
    constexpr int kRounds = 3;
    for (int t = 0; t < 2; ++t)
    {
        start([&] {
            for (int i = 0; i < kRounds; ++i)
                count(check(send, slice(send.proof), ctx));
        });
        start([&] {
            for (int i = 0; i < kRounds; ++i)
                count(check(refresh, slice(refresh.proof), ctx));
        });
        start([&] {
            for (int i = 0; i < kRounds; ++i)
                count(check(convertBack, slice(convertBack.proof), ctx));
        });
        start([&] {
            for (int i = 0; i < kRounds; ++i)
                count(check(clawback, slice(clawback.proof), ctx));
        });
        start([&] {
            for (int i = 0; i < kRounds; ++i)
                count(check(registration, slice(registration.proof), ctx));
        });
    }
    for (auto& thread : threads)
        thread->join();

    EXPECT_EQ(accepted.load(), 2 * 5 * kRounds);
    EXPECT_EQ(refused.load(), 0);
}

}  // namespace xrpl::lattice
