#include <xrpl/protocol/STValidation.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/to_string.h>  // IWYU pragma: keep
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STVector256.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>
#include <helpers/ThrowsOverflow.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace xrpl;
using xrpl::test::kEncodeTooLarge;
using xrpl::test::throwsOverflow;

namespace {

/**
 * Sign a validation, then read it back without checking the signature, so
 * isValid() has not run yet and runs on the first call. The key comes from a
 * fixed seed, so a failure that depends on the key or signature bytes can be
 * reproduced.
 *
 * @return The deserialized validation.
 */
std::unique_ptr<STValidation>
makeRoundTrippedValidation()
{
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("STValidation test"));

    STValidation const original(
        NetClock::time_point{NetClock::duration{1000}},
        publicKey,
        secretKey,
        calcNodeID(publicKey),
        [](STValidation& val) {
            val.setFieldH256(sfLedgerHash, UInt256{1});
            val.setFieldU32(sfLedgerSequence, 42);
        });

    Blob const serialized = original.getSerialized();
    SerialIter sit(makeSlice(serialized));

    return std::make_unique<STValidation>(
        std::ref(sit),
        [](PublicKey const& pk) { return calcNodeID(pk); },
        STValidation::DeserializeOptions{.checkSignature = false, .requireCanonicalOrder = false});
}

}  // namespace

// A validation whose signature we produced ourselves must verify. Without this
// the negative test below could pass for the wrong reason.
TEST(STValidation, is_valid_accepts_a_correctly_signed_validation)
{
    auto const val = makeRoundTrippedValidation();
    EXPECT_TRUE(val->isValid());
}

// isValid() checks the signature by re-serializing the signed fields, which can
// throw on a field large enough that its length has no encoding. isValid() is
// noexcept, so it must report the validation as invalid rather than propagate.
// The failure is not remembered, so the same object verifies again once it can
// be serialized.
TEST(STValidation, is_valid_absorbs_a_serialization_failure_without_remembering_it)
{
    auto const val = makeRoundTrippedValidation();

    // One entry past the largest field length the serializer can write a header
    // for. Every entry is 32 bytes, so round up to a whole entry.
    std::size_t const numEntries =
        (static_cast<std::size_t>(Serializer::kMaxValueOfLengthFor3ByteHeader) / UInt256::size()) +
        1;
    ASSERT_GT(
        numEntries * UInt256::size(),
        static_cast<std::size_t>(Serializer::kMaxValueOfLengthFor3ByteHeader));

    std::vector<UInt256> entries(numEntries, UInt256{1});
    val->setFieldV256(sfAmendments, STVector256{std::move(entries)});

    // Serializing really does fail on the length check, so the test below
    // exercises the catch and not some other path. Only the throw matters
    // here, so the hash is discarded explicitly.
    ASSERT_TRUE(
        throwsOverflow([&val] { static_cast<void>(val->getSigningHash()); }, kEncodeTooLarge));

    EXPECT_FALSE(val->isValid());

    // sfAmendments was never part of the signed object, so removing it leaves
    // exactly the fields the signature covers. The second call must therefore
    // check the signature again and accept it. Had the first call remembered
    // its failure, it would skip the check and keep reporting invalid.
    val->makeFieldAbsent(sfAmendments);
    EXPECT_TRUE(val->isValid());
}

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
