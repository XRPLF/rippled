#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <gtest/gtest.h>
#include <helpers/TxTest.h>
#include <tx/wasm/fixtures/RealHostFixture.h>
#include <tx/wasm/fixtures/WasmLedger.h>

#include <cstdint>

namespace xrpl::test {

struct CheckSignatureImpl : RealHostFixture
{
};

struct CheckSignatureWithoutFalcon : testing::Test, WasmLedger
{
    CheckSignatureWithoutFalcon() : WasmLedger(allFeatures() - featureQuantumFalcon)
    {
    }
};

struct CheckSignatureWithoutShrincs : testing::Test, WasmLedger
{
    CheckSignatureWithoutShrincs() : WasmLedger(allFeatures() - featureQuantumShrincs)
    {
    }
};

struct CheckSignatureWithoutSphincs : testing::Test, WasmLedger
{
    CheckSignatureWithoutSphincs() : WasmLedger(allFeatures() - featureQuantumSphincs)
    {
    }
};

struct CheckSignatureWithoutMLDSA65 : testing::Test, WasmLedger
{
    CheckSignatureWithoutMLDSA65() : WasmLedger(allFeatures() - featureQuantumMLDSA65)
    {
    }
};

TEST_F(CheckSignatureImpl, valid_signature)
{
    auto const kp = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const& pk = kp.first;
    auto const& sk = kp.second;
    auto const& message = std::string{"hello signature"};
    auto const sig = sign(pk, sk, Slice(message.data(), message.size()));

    auto const result = makeHost()->checkSignature(
        Slice{message.data(), message.size()}, Slice{sig.data(), sig.size()}, pk);
    expectValue(result, std::int32_t{1});
}

TEST_F(CheckSignatureImpl, invalid_signature)
{
    auto const kp = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const& pk = kp.first;
    auto const& sk = kp.second;
    auto const& message = std::string{"hello signature"};
    auto const sig = sign(pk, sk, Slice(message.data(), message.size()));
    auto const badSignature = std::string(sig.size(), 0xFF);

    auto const result = makeHost()->checkSignature(
        Slice{message.data(), message.size()}, Slice{badSignature.data(), badSignature.size()}, pk);
    expectValue(result, std::int32_t{0});
}

TEST_F(CheckSignatureImpl, invalid_public_key)
{
    auto const kp = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const kp2 = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const& pk = kp.first;
    auto const& sk = kp.second;
    auto const& message = std::string{"hello signature"};
    auto const sig = sign(pk, sk, Slice(message.data(), message.size()));

    auto const result = makeHost()->checkSignature(
        Slice{message.data(), message.size()}, Slice{sig.data(), sig.size()}, kp2.first);
    expectValue(result, std::int32_t{0});
}

TEST_F(CheckSignatureImpl, empty_signature)
{
    auto const kp = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const& pk = kp.first;
    auto const& message = std::string{"hello signature"};

    auto const result =
        makeHost()->checkSignature(Slice{message.data(), message.size()}, Slice{}, pk);
    expectValue(result, std::int32_t{0});
}

TEST_F(CheckSignatureImpl, empty_message)
{
    auto const kp = generateKeyPair(KeyType::Secp256k1, randomSeed());
    auto const& pk = kp.first;
    auto const& sk = kp.second;
    auto const& message = std::string{"hello signature"};
    auto const sig = sign(pk, sk, Slice(message.data(), message.size()));

    auto const result = makeHost()->checkSignature(Slice{}, Slice{sig.data(), sig.size()}, pk);
    expectValue(result, std::int32_t{0});
}

TEST_F(CheckSignatureImpl, falcon_signature_with_quantum_falcon)
{
    auto const msg = signMessage("hello signature", KeyType::Falcon);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectValue(result, std::int32_t{1});
}

TEST_F(CheckSignatureWithoutFalcon, falcon_key_without_quantum_falcon)
{
    auto const msg = signMessage("hello signature", KeyType::Falcon);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectError(result, HostFunctionError::InvalidParams);
}

TEST_F(CheckSignatureImpl, shrincs_signature_with_quantum_shrincs)
{
    auto const msg = signMessage("hello signature", KeyType::Shrincs);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectValue(result, std::int32_t{1});
}

TEST_F(CheckSignatureWithoutShrincs, shrincs_key_without_quantum_shrincs)
{
    auto const msg = signMessage("hello signature", KeyType::Shrincs);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectError(result, HostFunctionError::InvalidParams);
}

TEST_F(CheckSignatureImpl, sphincs_signature_with_quantum_sphincs)
{
    auto const msg = signMessage("hello signature", KeyType::Sphincs);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectValue(result, std::int32_t{1});
}

TEST_F(CheckSignatureWithoutSphincs, sphincs_key_without_quantum_sphincs)
{
    auto const msg = signMessage("hello signature", KeyType::Sphincs);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectError(result, HostFunctionError::InvalidParams);
}

TEST_F(CheckSignatureImpl, mldsa65_signature_with_quantum_mldsa65)
{
    auto const msg = signMessage("hello signature", KeyType::MLDSA65);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectValue(result, std::int32_t{1});
}

TEST_F(CheckSignatureWithoutMLDSA65, mldsa65_key_without_quantum_mldsa65)
{
    auto const msg = signMessage("hello signature", KeyType::MLDSA65);

    auto const result = makeHost()->checkSignature(
        makeSlice(msg.message), makeSlice(msg.signature), makeSlice(msg.publicKey));
    expectError(result, HostFunctionError::InvalidParams);
}

}  // namespace xrpl::test
