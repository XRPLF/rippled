#include <xrpl/protocol/STValidation.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>

#include <memory>
#include <stdexcept>
#include <utility>

namespace xrpl {

TEST(STValidation, invalid_signature_is_logged_with_the_validation)
{
    auto const [publicKey, secretKey] = randomKeyPair(KeyType::Secp256k1);
    STValidation const signedValidation{
        NetClock::time_point{}, publicKey, secretKey, calcNodeID(publicKey), [](STValidation& v) {
            v.setFieldH256(sfLedgerHash, UInt256{1});
            v.setFieldU32(sfLedgerSequence, 7);
        }};

    // The signature is the last field, so a change of the last byte breaks it and no other field.
    auto blob = signedValidation.getSerialized();
    ASSERT_FALSE(blob.empty());
    blob.back() ^= 0x01;

    // The constructor reports to the debug journal, which is a process-wide sink.
    auto previous = setDebugLogSink(std::make_unique<test::CaptureSink>(beast::Severity::Error));

    SerialIter sit{makeSlice(blob)};
    EXPECT_THROW(
        STValidation(
            sit,
            [](PublicKey const& pk) { return calcNodeID(pk); },
            STValidation::DeserializeOptions{
                .checkSignature = true,
                .requireCanonicalOrder = false,
            }),
        std::runtime_error);

    auto const captured = setDebugLogSink(std::move(previous));
    ASSERT_TRUE(captured);
    auto const text = dynamic_cast<test::CaptureSink const&>(*captured).messages();
    EXPECT_TRUE(text.starts_with("Invalid signature in validation: {")) << text;
    EXPECT_TRUE(text.contains(R"("LedgerSequence":7)")) << text;
}

}  // namespace xrpl
