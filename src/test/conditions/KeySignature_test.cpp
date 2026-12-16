#include <test/jtx/escrow.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/conditions/Condition.h>
#include <xrpl/conditions/Fulfillment.h>
#include <xrpl/conditions/detail/KeySignature.h>
#include <xrpl/conditions/detail/error.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/SeqProxy.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::cryptoconditions {

class KeySignature_test : public beast::unit_test::Suite
{
    // A fulfillment made from the bytes of a key and of a signature, with no
    // check of either.
    static KeySignature
    makeFulfillment(std::vector<std::uint8_t> const& key, std::vector<std::uint8_t> const& sig)
    {
        return {Buffer{key.data(), key.size()}, Buffer{sig.data(), sig.size()}};
    }

    void
    testAlgorithms()
    {
        using namespace test::jtx;

        for (auto const& algorithm : kKeyAlgorithms)
        {
            testcase(std::string{"Key signature "} + to_string(algorithm.type));

            auto const [pk, sk] = generateKeyPair(algorithm.type, generateSeed("signer"));
            auto const owner = calcAccountID(pk);
            std::uint32_t const seq = 7;
            std::uint32_t const networkID = 21'337;

            std::error_code ec;

            auto const conditionBytes = escrow::keyCondition(pk);
            BEAST_EXPECTS(
                conditionBytes.size() == (algorithm.publicKeySize < 128 ? 39 : 40),
                std::to_string(conditionBytes.size()));
            auto const condition = Condition::deserialize(conditionBytes, ec);
            if (!BEAST_EXPECTS(condition != nullptr, ec.message()))
                continue;
            BEAST_EXPECTS(
                condition->type == Type::KeySignature,
                std::to_string(safeCast<int>(condition->type)));
            BEAST_EXPECTS(
                condition->cost == algorithm.publicKeySize, std::to_string(condition->cost));

            auto const fulfillment =
                Fulfillment::deserialize(escrow::keyFulfillment(pk, sk, owner, seq, networkID), ec);
            if (!BEAST_EXPECTS(fulfillment != nullptr, ec.message()))
                continue;
            BEAST_EXPECTS(
                fulfillment->type() == Type::KeySignature,
                std::to_string(safeCast<int>(fulfillment->type())));
            BEAST_EXPECTS(
                fulfillment->cost() == algorithm.publicKeySize,
                std::to_string(fulfillment->cost()));
            BEAST_EXPECTS(
                fulfillment->fingerprint() == condition->fingerprint,
                strHex(Slice{fulfillment->fingerprint()}));
            BEAST_EXPECT(match(*fulfillment, *condition));

            // The message is the prefix 'E', 'C', 'D', the network id
            // 21,337 and the key of the escrow.
            std::vector<std::uint8_t> message{0x45, 0x43, 0x44, 0x00, 0x00, 0x00, 0x53, 0x59};
            auto const key = keylet::escrow(owner, SeqProxy::rawSequence(seq)).key;
            message.insert(message.end(), key.begin(), key.end());
            BEAST_EXPECT(validate(*fulfillment, *condition, makeSlice(message)));

            // A signature is for one network: network id 21,336 is refused.
            message[7] = 0x58;
            BEAST_EXPECT(!validate(*fulfillment, *condition, makeSlice(message)));
        }
    }

    void
    testWeakEd25519Key()
    {
        testcase("Weak Ed25519 key");

        // The key is the neutral point of the curve. With it, the signature
        // of the neutral point and the scalar zero satisfies the Ed25519
        // equation for every message, so only the check of the key refuses
        // it.
        auto const& point = kEd25519SmallOrderPoints[0];
        std::vector<std::uint8_t> const key{point.begin(), point.end()};
        std::vector<std::uint8_t> signature(64, 0x00);
        signature[0] = 0x01;
        std::vector<std::uint8_t> const message(40, 0x00);
        BEAST_EXPECT(!makeFulfillment(key, signature).validate(makeSlice(message)));
    }

    void
    testUnknownKeys()
    {
        testcase("Key of no algorithm");

        std::vector<std::uint8_t> const message(40, 0x00);
        std::vector<std::uint8_t> const signature(64, 0x00);

        // One byte more than a secp256k1 key.
        std::vector<std::uint8_t> longKey(34, 0x00);
        longKey[0] = 0x02;
        BEAST_EXPECT(!makeFulfillment(longKey, signature).validate(makeSlice(message)));

        // The size of a key, with a first byte that no algorithm has.
        std::vector<std::uint8_t> badHeaderKey(33, 0x00);
        badHeaderKey[0] = 0x05;
        BEAST_EXPECT(!makeFulfillment(badHeaderKey, signature).validate(makeSlice(message)));

        // A key of 46,593 bytes is larger than the limit of the other
        // fulfillment types. The bytes are the fulfillment `A5 len 80 len
        // <key> 81 len <signature>` with a signature of one zero byte.
        std::vector<std::uint8_t> blob{0xA5, 0x82, 0xB6, 0x08, 0x80, 0x82, 0xB6, 0x01};
        std::mt19937 rng{46'593};
        for (std::size_t i = 0; i != 46'593; ++i)
            blob.push_back(static_cast<std::uint8_t>(rng()));
        blob.insert(blob.end(), {0x81, 0x01, 0x00});

        std::error_code ec;
        auto const fulfillment = Fulfillment::deserialize(makeSlice(blob), ec);
        if (!BEAST_EXPECTS(fulfillment != nullptr, ec.message()))
            return;
        BEAST_EXPECTS(fulfillment->cost() == 46'593, std::to_string(fulfillment->cost()));
        BEAST_EXPECT(!fulfillment->validate(makeSlice(message)));
    }

    void
    testMalformed()
    {
        testcase("Malformed key signature");

        std::pair<std::vector<std::uint8_t>, Error> const malformed[] = {
            // The signature is missing.
            {{0xA5, 0x02, 0x80, 0x00}, Error::ShortPreamble},
            // The signature comes before the key.
            {{0xA5, 0x04, 0x81, 0x00, 0x80, 0x00}, Error::UnexpectedTag},
            // The key says that it has more bytes than the fulfillment.
            {{0xA5, 0x04, 0x80, 0x05, 0x81, 0x00}, Error::BufferUnderfull},
            // The key has a length of 2^32 + 1 bytes, which does not fit the
            // 32-bit count of the octet string parser.
            {{0xA5, 0x0A, 0x80, 0x85, 0x01, 0x00, 0x00, 0x00, 0x01, 0xAA, 0x81, 0x00},
             Error::BufferUnderfull},
            // A third field follows the signature.
            {{0xA5, 0x06, 0x80, 0x00, 0x81, 0x00, 0x80, 0x00}, Error::TrailingGarbage},
        };

        for (auto const& [blob, expected] : malformed)
        {
            std::error_code ec;
            BEAST_EXPECT(Fulfillment::deserialize(makeSlice(blob), ec) == nullptr);
            BEAST_EXPECTS(ec == expected, ec.message());
        }
    }

public:
    void
    run() override
    {
        testAlgorithms();
        testWeakEd25519Key();
        testUnknownKeys();
        testMalformed();
    }
};

BEAST_DEFINE_TESTSUITE(KeySignature, conditions, xrpl);

}  // namespace xrpl::cryptoconditions
