#include <xrpld/overlay/detail/PQRatchet.h>

#include <xrpld/overlay/detail/Tuning.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

#include <openssl/tls1.h>
#include <openssl/types.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace xrpl {

namespace {

constexpr std::string_view kExporterLabel = "EXPORTER-xrpld-pq-ratchet";
constexpr std::string_view kEpochInfo = "xrpld pq-ratchet v1";
constexpr std::string_view kOutboundToInbound = "out->in";
constexpr std::string_view kInboundToOutbound = "in->out";

/**
 * The nonce of a direction's record number: 4 zero bytes, then the number big-endian.
 */
AesGcmNonce
nonceOf(std::uint64_t counter)
{
    AesGcmNonce nonce{};
    for (std::size_t i = 0; i != 8; ++i)
        nonce[nonce.size() - 1 - i] = static_cast<std::uint8_t>(counter >> (8 * i));
    return nonce;
}

void
erase(SymmetricKey& key)
{
    secureErase(key.data(), key.size());
}

Slice
slice(SymmetricKey const& key)
{
    return {key.data(), key.size()};
}

}  // namespace

PQRatchet::PQRatchet(Side side, SymmetricKey const& epochKey, Clock::time_point now)
    : side_(side), epochKey_(epochKey), epochStart_(now.time_since_epoch().count())
{
    setKey(send_, epochKey_, side_ == Side::Outbound);
    setKey(receive_, epochKey_, side_ == Side::Inbound);
}

std::unique_ptr<PQRatchet>
PQRatchet::fromExporter(SSL* ssl, Side side, Clock::time_point now)
{
    SymmetricKey key{};
    if (SSL_export_keying_material(
            ssl,
            key.data(),
            key.size(),
            kExporterLabel.data(),
            kExporterLabel.size(),
            nullptr,
            0,
            0) != 1)
        return nullptr;
    auto ratchet = std::make_unique<PQRatchet>(side, key, now);
    erase(key);
    return ratchet;
}

PQRatchet::~PQRatchet()
{
    erase(epochKey_);
    erase(send_.key);
    erase(receive_.key);
    if (pendingReceive_)
        erase(*pendingReceive_);
}

void
PQRatchet::setKey(Direction& direction, SymmetricKey const& epochKey, bool outboundToInbound)
{
    auto next = hkdfSha256(
        Slice{}, slice(epochKey), outboundToInbound ? kOutboundToInbound : kInboundToOutbound);
    erase(direction.key);
    direction.key = next;
    direction.counter = 0;
    erase(next);
}

void
PQRatchet::setEpochKey(SymmetricKey& next)
{
    erase(epochKey_);
    epochKey_ = next;
    erase(next);
}

void
PQRatchet::finishEpoch(Clock::time_point now)
{
    sealedThisEpoch_ = 0;
    epochStart_ = now.time_since_epoch().count();
    ++epoch_;
}

Buffer
PQRatchet::seal(Slice message)
{
    auto const body = aes256GcmSeal(send_.key, nonceOf(send_.counter++), message);
    Buffer record(kLengthBytes + body.size());
    auto const n = body.size();
    record.data()[0] = static_cast<std::uint8_t>(n >> 24);
    record.data()[1] = static_cast<std::uint8_t>(n >> 16);
    record.data()[2] = static_cast<std::uint8_t>(n >> 8);
    record.data()[3] = static_cast<std::uint8_t>(n);
    std::memcpy(record.data() + kLengthBytes, body.data(), n);
    ++sealedThisEpoch_;
    sealedOut_ += record.size();
    return record;
}

std::optional<Buffer>
PQRatchet::open(Slice body)
{
    auto plaintext = aes256GcmOpen(receive_.key, nonceOf(receive_.counter), body);
    if (!plaintext)
        return std::nullopt;
    ++receive_.counter;
    openedIn_ += kLengthBytes + body.size();
    return plaintext;
}

std::optional<std::string>
PQRatchet::onTimer(Clock::time_point now, Sender const& send)
{
    if (side_ != Side::Outbound)
        return std::nullopt;

    if (pendingPair_)
    {
        if (++pendingTicks_ >= 2)
            return "PQ ratchet: no ciphertext for the key";
        return std::nullopt;
    }

    auto const age = now - Clock::time_point(Clock::duration(epochStart_.load()));
    if (age < tuning::kPQRatchetMinGap ||
        (sealedThisEpoch_ < tuning::kPQRatchetMessages && age < tuning::kPQRatchetInterval))
        return std::nullopt;

    pendingPair_ = MLKEMKeyPair::generate(MLKEMVariant::MLKEM768);
    pendingTicks_ = 0;
    auto const key = pendingPair_->encapsulationKey();
    protocol::TMPQRatchet m;
    m.set_key(key.data(), key.size());
    send(m);
    return std::nullopt;
}

std::optional<std::string>
PQRatchet::onRatchet(protocol::TMPQRatchet const& m, Clock::time_point now, Sender const& send)
{
    if (int{m.has_key()} + int{m.has_ciphertext()} + int{m.has_done()} != 1)
        return "PQ ratchet: a message sets exactly one field";

    if (side_ == Side::Outbound)
    {
        if (!m.has_ciphertext())
            return "PQ ratchet: key or done at the outbound side";
        if (!pendingPair_)
            return "PQ ratchet: ciphertext with no ratchet pending";

        auto secret = pendingPair_->decapsulate(makeSlice(m.ciphertext()));
        pendingPair_.reset();
        if (!secret)
            return "PQ ratchet: bad ciphertext";
        auto next = hkdfSha256(slice(epochKey_), slice(*secret), kEpochInfo);
        erase(*secret);

        setKey(receive_, next, false);
        protocol::TMPQRatchet done;
        done.set_done(true);
        send(done);
        setKey(send_, next, true);
        setEpochKey(next);
        finishEpoch(now);
        return std::nullopt;
    }

    if (m.has_ciphertext())
        return "PQ ratchet: ciphertext at the inbound side";

    if (m.has_key())
    {
        if (pendingReceive_)
            return "PQ ratchet: second key before done";
        if (now - Clock::time_point(Clock::duration(epochStart_.load())) <
            tuning::kPQRatchetMinGap / 2)
            return "PQ ratchet: key too soon after the last ratchet";

        auto sent = mlkemEncapsulate(MLKEMVariant::MLKEM768, makeSlice(m.key()));
        if (!sent)
            return "PQ ratchet: bad key";
        auto next = hkdfSha256(slice(epochKey_), slice(sent->sharedSecret), kEpochInfo);
        erase(sent->sharedSecret);

        protocol::TMPQRatchet reply;
        reply.set_ciphertext(sent->ciphertext.data(), sent->ciphertext.size());
        send(reply);
        setKey(send_, next, false);
        Direction nextReceive;
        setKey(nextReceive, next, true);
        pendingReceive_ = nextReceive.key;
        erase(nextReceive.key);
        setEpochKey(next);
        return std::nullopt;
    }

    if (!m.done())
        return "PQ ratchet: done is false";
    if (!pendingReceive_)
        return "PQ ratchet: done with no ratchet pending";
    erase(receive_.key);
    receive_.key = *pendingReceive_;
    receive_.counter = 0;
    erase(*pendingReceive_);
    pendingReceive_.reset();
    finishEpoch(now);
    return std::nullopt;
}

json::Value
PQRatchet::json(Clock::time_point now) const
{
    json::Value ret(json::ValueType::Object);
    ret[jss::kem] = "ML-KEM-768";
    ret[jss::epoch] = static_cast<json::UInt>(epoch_.load());
    ret[jss::age] =
        static_cast<json::UInt>(std::chrono::duration_cast<std::chrono::seconds>(
                                    now - Clock::time_point(Clock::duration(epochStart_.load())))
                                    .count());
    ret[jss::sealed_out] = std::to_string(sealedOut_.load());
    ret[jss::opened_in] = std::to_string(openedIn_.load());
    return ret;
}

}  // namespace xrpl
