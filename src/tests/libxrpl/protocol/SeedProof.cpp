#include <xrpl/basics/Blob.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Protocol.h>

#include <gtest/gtest.h>
#include <rs_recover_cxxbridge/lib.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace xrpl {

namespace {

// The proof files are made by `recover-prove` (crates/recover/prover). Their inputs, and each
// binding computed a second time with Python's hashlib, are the `b_vectors` of
// quantum-signatures/data/recovery-vectors.json in the plan store.
struct Vector
{
    char const* file;
    char const* binding;
    char const* account;
};

// NetworkID 0, Owner rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh, Account
// rhyKhUprSx9a4hNyaEkqnH6Si6Bz8rBt67, sequence 10; the secp256k1 key of the family seed
// snoPBrXtMeMyMHUVTgbuqAfg1SUTb.
constexpr Vector kSecp256k1Seed{
    .file = "seed-proof-secp256k1.bin",
    .binding = "521BD411451247C984C65C3C1778DDC4C7F5492992E7424978CDE965072C4267",
    .account = "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh",
};

// NetworkID 0, Owner rPMh7Pi9ct699iZUTWaytJUoHcJ7cgyziK, Account
// rhyKhUprSx9a4hNyaEkqnH6Si6Bz8rBt67, sequence 10; the Ed25519 key of the same family seed.
constexpr Vector kEd25519Seed{
    .file = "seed-proof-ed25519.bin",
    .binding = "87A1114D52505A264AC204B5A07B80E462E525488208C1DE469416315E36E52D",
    .account = "rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf",
};

// NetworkID 0, Owner rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf, Account
// rshhxAoaNhfqzBupwXQZZ4AQ5FCcp9W1hx, sequence 10; the 32-byte Ed25519 secret
// 93D09224D09221B8845E7A9772E0D6259CD01029C557CD95978CC674E0192B25.
constexpr Vector kEd25519Secret{
    .file = "seed-proof-ed25519-secret.bin",
    .binding = "A1C2FEEA55B2F5E618906C8418A6A15660AA336E2329A8E94400597E764130BB",
    .account = "rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf",
};

// The journal of seed-proof-other-program.bin ends with this binding, so only its image ID
// refuses it.
constexpr char const* kOtherProgramBinding =
    "1F2A0B5F2DB3D0F3E8E5B7A0C2B8B0E8B5B0A0F1A2B3C4D5E6F708192A3B4C5D";

Blob
unhex(char const* hex)
{
    auto blob = strUnHex(hex);
    if (!blob)
        throw std::invalid_argument("not hex");
    return *blob;
}

// Reads a file of the `data` directory beside this source file.
Blob
readData(char const* name)
{
    auto const path = std::filesystem::path(__FILE__).parent_path() / "data" / name;
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read " + path.string());
    return Blob(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The AccountID that the verifier reads from `proof`, or std::nullopt when it refuses the proof.
std::optional<AccountID>
verify(Blob const& proof, Blob const& binding)
{
    AccountID account;
    if (!rs::recover::verify(
            {proof.data(), proof.size()},
            {binding.data(), binding.size()},
            {account.data(), account.size()}))
        return std::nullopt;
    return account;
}

void
expectAccepted(Vector const& vector)
{
    auto const account = verify(readData(vector.file), unhex(vector.binding));
    ASSERT_TRUE(account.has_value()) << vector.file;
    EXPECT_EQ(toBase58(*account), vector.account);
}

void
expectFlippedByteRefused(Vector const& vector)
{
    auto proof = readData(vector.file);
    proof[proof.size() / 2] ^= 1;
    EXPECT_FALSE(verify(proof, unhex(vector.binding)).has_value()) << vector.file;
}

void
expectRefused(char const* file, char const* binding = kSecp256k1Seed.binding)
{
    EXPECT_FALSE(verify(readData(file), unhex(binding)).has_value()) << file;
}

}  // namespace

TEST(SeedProof, secp256k1_seed_proof_accepted)
{
    expectAccepted(kSecp256k1Seed);
}

TEST(SeedProof, ed25519_seed_proof_accepted)
{
    expectAccepted(kEd25519Seed);
}

TEST(SeedProof, ed25519_secret_proof_accepted)
{
    expectAccepted(kEd25519Secret);
}

TEST(SeedProof, flipped_byte_refused)
{
    expectFlippedByteRefused(kSecp256k1Seed);
}

TEST(SeedProof, ed25519_seed_proof_flipped_byte_refused)
{
    expectFlippedByteRefused(kEd25519Seed);
}

TEST(SeedProof, ed25519_secret_proof_flipped_byte_refused)
{
    expectFlippedByteRefused(kEd25519Secret);
}

TEST(SeedProof, another_binding_refused)
{
    expectRefused(kSecp256k1Seed.file, kEd25519Seed.binding);
}

TEST(SeedProof, binding_or_account_of_wrong_size_refused)
{
    auto const proof = readData(kSecp256k1Seed.file);
    auto binding = unhex(kSecp256k1Seed.binding);
    std::array<std::uint8_t, 21> account{};
    EXPECT_FALSE(
        rs::recover::verify(
            {proof.data(), proof.size()},
            {binding.data(), binding.size()},
            {account.data(), account.size()}));

    binding.push_back(0);
    EXPECT_FALSE(verify(proof, binding).has_value());
}

TEST(SeedProof, receipt_of_another_program_refused)
{
    expectRefused("seed-proof-other-program.bin", kOtherProgramBinding);
}

TEST(SeedProof, composite_receipt_refused)
{
    expectRefused("seed-proof-composite.bin");
}

TEST(SeedProof, groth16_receipt_refused)
{
    expectRefused("seed-proof-groth16.bin");
}

TEST(SeedProof, non_zero_exit_code_refused)
{
    expectRefused("seed-proof-exit-code.bin");
}

// setenv and unsetenv are POSIX only, and MSVC does not have them.
#ifndef _MSC_VER

// RISC0_DEV_MODE is the variable that makes the vendor's default verifier accept a fake receipt.
TEST(SeedProof, dev_mode_variable_changes_no_answer)
{
    char const* const name = "RISC0_DEV_MODE";
    std::optional<std::string> saved;
    if (char const* const value = std::getenv(name); value != nullptr)
        saved = value;

    unsetenv(name);
    expectRefused("seed-proof-fake.bin");
    expectAccepted(kSecp256k1Seed);

    setenv(name, "1", 1);
    expectRefused("seed-proof-fake.bin");
    expectAccepted(kSecp256k1Seed);

    if (saved)
    {
        setenv(name, saved->c_str(), 1);
    }
    else
    {
        unsetenv(name);
    }
}

#endif

TEST(SeedProof, length_prefix_over_the_limit_refused)
{
    // A succinct receipt whose seal claims 2^62 words.
    Blob proof(76, 0);
    proof[0] = 1;
    proof[11] = 0x40;
    EXPECT_FALSE(verify(proof, unhex(kSecp256k1Seed.binding)).has_value());
}

TEST(SeedProof, nested_composite_receipts_refused)
{
    // A composite receipt with no segment and one assumption receipt, which is such a receipt
    // again, as deep as the size limit allows: 20 bytes for each level. A decode of these bytes
    // calls itself once for each level.
    // The variant index 0, a list of 0 segments and a list of 1 assumption receipt.
    std::array<std::uint8_t, 20> level{};
    level[12] = 1;
    Blob proof;
    proof.reserve(kMaxRecoveryProofBytes);
    while (proof.size() + level.size() <= kMaxRecoveryProofBytes)
        proof.insert(proof.end(), level.begin(), level.end());
    proof.resize(kMaxRecoveryProofBytes, 0);

    AccountID account;
    EXPECT_FALSE(
        rs::recover::read_account({proof.data(), proof.size()}, {account.data(), account.size()}));
    EXPECT_FALSE(verify(proof, unhex(kSecp256k1Seed.binding)).has_value());
}

TEST(SeedProof, size_limit_is_the_protocol_constant)
{
    auto const binding = unhex(kSecp256k1Seed.binding);
    EXPECT_FALSE(verify(Blob{}, binding).has_value());

    // The decoder ignores bytes after the receipt, so a padded proof shows on which side of
    // the limit the verifier still decodes.
    auto proof = readData(kSecp256k1Seed.file);
    ASSERT_LT(proof.size(), kMaxRecoveryProofBytes);
    proof.resize(kMaxRecoveryProofBytes, 0);
    EXPECT_TRUE(verify(proof, binding).has_value());

    proof.push_back(0);
    EXPECT_FALSE(verify(proof, binding).has_value());
}

TEST(SeedProof, eight_threads_agree)
{
    auto const proof = readData(kSecp256k1Seed.file);
    auto const binding = unhex(kSecp256k1Seed.binding);

    std::array<std::optional<AccountID>, 8> results;
    {
        std::vector<std::jthread> threads;
        threads.reserve(results.size());
        for (auto& result : results)
            threads.emplace_back([&] { result = verify(proof, binding); });
    }

    for (auto const& result : results)
    {
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(toBase58(*result), kSecp256k1Seed.account);
    }
}

}  // namespace xrpl
