#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

//! The verifier of the QuantumRecover seed proof.
//!
//! A proof is a RISC Zero succinct receipt of the program in `guest/`. The
//! program derives an AccountID from a secret witness and writes 52 bytes as
//! its public output: the AccountID (20 bytes), then the binding (32 bytes)
//! that the prover gave it.
//!
//! Every server must give the same answer for the same bytes, so nothing here
//! reads the environment, and a panic is an answer of false.

use bincode::Options;
use risc0_zkvm::{
    ExitCode, InnerReceipt, Receipt, SuccinctReceiptVerifierParameters, VerifierContext, digest,
    sha::Digest,
};

#[cxx::bridge(namespace = "rs::recover")]
mod ffi {
    extern "Rust" {
        /// Writes the AccountID that a seed proof names to the 20-byte
        /// `account`, and does not check the proof's seal: the answer says
        /// what the proof claims, not that the claim holds.
        ///
        /// True only for a succinct receipt of at most 245,663 bytes whose
        /// program ended with exit code 0 and whose output has 52 bytes.
        /// Returns false, and writes nothing, for each other proof and an
        /// `account` that is not 20 bytes. Never panics, and reads no
        /// environment variable.
        fn read_account(proof: &[u8], account: &mut [u8]) -> bool;

        /// Checks a seed proof against a 32-byte `binding` and writes the
        /// AccountID that the proof carries to the 20-byte `account`.
        ///
        /// True only for a succinct receipt of the derivation program, of at
        /// most 245,663 bytes, whose program ended with exit code 0 and whose
        /// output ends with `binding`. Returns false, and writes nothing, for
        /// each other proof, a `binding` that is not 32 bytes and an `account`
        /// that is not 20 bytes. Never panics, and reads no environment
        /// variable.
        fn verify(proof: &[u8], binding: &[u8], account: &mut [u8]) -> bool;
    }
}

/// The largest proof, in bytes, that is decoded: `kMaxRecoveryProofBytes` of
/// `xrpl/protocol/Protocol.h`.
const MAX_PROOF_BYTES: usize = 245_663;

/// The image ID of the program in `guest/`. `recover-prove image-id` (in
/// `prover/`) prints it. It is the statement that a proof proves: a receipt of
/// each other program is refused.
const IMAGE_ID: Digest =
    digest!("b5d987b40e17701a50ff4991962ebb853d7903a19d3124fca0e3af19fff2a49d");

/// The variant index of `InnerReceipt::Succinct` in the encoding of a receipt.
const SUCCINCT_VARIANT: u32 = 1;

const ACCOUNT_BYTES: usize = 20;
const BINDING_BYTES: usize = 32;
const JOURNAL_BYTES: usize = ACCOUNT_BYTES + BINDING_BYTES;

/// The check that refused a proof.
#[derive(Debug, PartialEq, Eq)]
enum Refusal {
    /// Empty, or longer than the limit.
    Size,
    /// The bytes are not a receipt, or a length in them passes the limit.
    Decode,
    /// A composite, Groth16 or development-mode receipt.
    Kind,
    /// The program did not end with exit code 0.
    ExitCode,
    /// The output is not 52 bytes.
    Journal,
    /// The output does not end with the binding.
    Binding,
    /// The seal does not prove the output for the image ID.
    Seal,
}

fn read_account(proof: &[u8], account: &mut [u8]) -> bool {
    if account.len() != ACCOUNT_BYTES {
        return false;
    }
    match no_panic(|| decode(proof, MAX_PROOF_BYTES)) {
        Some(Ok(receipt)) => {
            account.copy_from_slice(&receipt.journal.bytes[..ACCOUNT_BYTES]);
            true
        }
        Some(Err(_)) | None => false,
    }
}

fn verify(proof: &[u8], binding: &[u8], account: &mut [u8]) -> bool {
    let Ok(binding) = <&[u8; BINDING_BYTES]>::try_from(binding) else {
        return false;
    };
    if account.len() != ACCOUNT_BYTES {
        return false;
    }
    match no_panic(|| check(proof, binding, MAX_PROOF_BYTES)) {
        Some(Ok(found)) => {
            account.copy_from_slice(&found);
            true
        }
        Some(Err(_)) | None => false,
    }
}

/// Runs `f`. `None` when it panics: a panic that crosses the bridge ends the
/// process.
fn no_panic<T>(f: impl FnOnce() -> T + std::panic::UnwindSafe) -> Option<T> {
    std::panic::catch_unwind(f).ok()
}

/// The receipt in `proof`, or the first check that refuses it. The receipt is
/// succinct, its program ended with exit code 0 and its output has 52 bytes.
/// Its seal is not checked. `limit` is the largest proof, in bytes, that is
/// decoded.
fn decode(proof: &[u8], limit: usize) -> Result<Receipt, Refusal> {
    if proof.is_empty() || proof.len() > limit {
        return Err(Refusal::Size);
    }
    // The receipt kind is the first field of the encoding: a 32-bit variant
    // index. It is read before the decode, because a composite receipt holds
    // composite receipts, and the decode of a proof that nests them thousands
    // deep overflows the stack. No part of a succinct receipt holds a receipt.
    if proof.get(..4) != Some(SUCCINCT_VARIANT.to_le_bytes().as_slice()) {
        return Err(Refusal::Kind);
    }
    // The encoding of `bincode::serialize`, with a byte limit: a length prefix
    // cannot ask for more memory than a proof may hold.
    let receipt: Receipt = bincode::DefaultOptions::new()
        .with_fixint_encoding()
        .allow_trailing_bytes()
        .with_limit(limit as u64)
        .deserialize(proof)
        .map_err(|_| Refusal::Decode)?;
    // A Groth16 receipt rests on a pairing, which a quantum computer breaks.
    // A composite receipt has no size bound. A fake receipt proves nothing.
    if !matches!(receipt.inner, InnerReceipt::Succinct(_)) {
        return Err(Refusal::Kind);
    }
    let claim = receipt.claim().map_err(|_| Refusal::Seal)?;
    let claim = claim.as_value().map_err(|_| Refusal::Seal)?;
    if claim.exit_code != ExitCode::Halted(0) {
        return Err(Refusal::ExitCode);
    }
    if receipt.journal.bytes.len() != JOURNAL_BYTES {
        return Err(Refusal::Journal);
    }
    Ok(receipt)
}

/// The AccountID that `proof` carries, or the first check that refuses it.
/// `limit` is the largest proof, in bytes, that is decoded.
fn check(
    proof: &[u8],
    binding: &[u8; BINDING_BYTES],
    limit: usize,
) -> Result<[u8; ACCOUNT_BYTES], Refusal> {
    let receipt = decode(proof, limit)?;
    let (found, bound) = receipt.journal.bytes.split_at(ACCOUNT_BYTES);
    if bound != binding {
        return Err(Refusal::Binding);
    }
    // `VerifierContext::default()` reads `RISC0_DEV_MODE` and panics when it is
    // set. This context reads no environment, and it holds the parameters of
    // the succinct receipt only.
    let context = VerifierContext::empty()
        .with_suites(VerifierContext::default_hash_suites())
        .with_succinct_verifier_parameters(SuccinctReceiptVerifierParameters::default());
    receipt
        .verify_with_context(&context, IMAGE_ID)
        .map_err(|_| Refusal::Seal)?;
    let mut account = [0u8; ACCOUNT_BYTES];
    account.copy_from_slice(found);
    Ok(account)
}

#[cfg(test)]
#[cfg_attr(coverage_nightly, coverage(off))]
mod tests {
    use super::*;

    // The inputs of each proof file, and each binding computed a second time
    // with Python's hashlib, are the `b_vectors` of the plan store's
    // `quantum-signatures/data/recovery-vectors.json`.
    const SECP256K1_SEED: &str = "seed-proof-secp256k1.bin";
    const SECP256K1_SEED_BINDING: [u8; 32] =
        hex("521BD411451247C984C65C3C1778DDC4C7F5492992E7424978CDE965072C4267");
    // rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh
    const SECP256K1_SEED_ACCOUNT: [u8; 20] = hex("B5F762798A53D543A014CAF8B297CFF8F2F937E8");
    // rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf
    const ED25519_ACCOUNT: [u8; 20] = hex("AA066C988C712815CC37AF71472B7CBBBD4E2A0A");

    /// The bytes of a string of upper-case hex digits.
    const fn hex<const N: usize>(text: &str) -> [u8; N] {
        const fn digit(c: u8) -> u8 {
            if c <= b'9' { c - b'0' } else { c - b'A' + 10 }
        }
        let text = text.as_bytes();
        assert!(text.len() == 2 * N);
        let mut out = [0u8; N];
        let mut i = 0;
        while i < N {
            out[i] = digit(text[2 * i]) << 4 | digit(text[2 * i + 1]);
            i += 1;
        }
        out
    }

    fn fixture(name: &str) -> Vec<u8> {
        let path = format!(
            "{}/../../src/tests/libxrpl/protocol/data/{name}",
            env!("CARGO_MANIFEST_DIR")
        );
        std::fs::read(&path).unwrap_or_else(|error| panic!("cannot read {path}: {error}"))
    }

    fn check_fixture(name: &str) -> Result<[u8; 20], Refusal> {
        check(&fixture(name), &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES)
    }

    #[test]
    fn secp256k1_seed_proof_gives_its_account() {
        assert_eq!(check_fixture(SECP256K1_SEED), Ok(SECP256K1_SEED_ACCOUNT));
    }

    #[test]
    fn ed25519_seed_proof_gives_its_account() {
        let binding = hex("87A1114D52505A264AC204B5A07B80E462E525488208C1DE469416315E36E52D");
        assert_eq!(
            check(
                &fixture("seed-proof-ed25519.bin"),
                &binding,
                MAX_PROOF_BYTES
            ),
            Ok(ED25519_ACCOUNT)
        );
    }

    #[test]
    fn ed25519_secret_proof_gives_its_account() {
        let binding = hex("A1C2FEEA55B2F5E618906C8418A6A15660AA336E2329A8E94400597E764130BB");
        assert_eq!(
            check(
                &fixture("seed-proof-ed25519-secret.bin"),
                &binding,
                MAX_PROOF_BYTES
            ),
            Ok(ED25519_ACCOUNT)
        );
    }

    #[test]
    fn flipped_seal_byte_is_refused_by_the_seal() {
        let mut proof = fixture(SECP256K1_SEED);
        proof[100] ^= 1;
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Seal)
        );
    }

    #[test]
    fn another_binding_is_refused() {
        let mut binding = SECP256K1_SEED_BINDING;
        binding[31] ^= 1;
        assert_eq!(
            check(&fixture(SECP256K1_SEED), &binding, MAX_PROOF_BYTES),
            Err(Refusal::Binding)
        );
    }

    // The receipt is valid for its own program, and its output has the form
    // and the binding that the check wants, so only the image ID refuses it.
    #[test]
    fn receipt_of_another_program_is_refused_by_the_seal() {
        let binding = hex("1F2A0B5F2DB3D0F3E8E5B7A0C2B8B0E8B5B0A0F1A2B3C4D5E6F708192A3B4C5D");
        assert_eq!(
            check(
                &fixture("seed-proof-other-program.bin"),
                &binding,
                MAX_PROOF_BYTES
            ),
            Err(Refusal::Seal)
        );
    }

    #[test]
    fn fake_receipt_is_refused_by_its_kind() {
        assert_eq!(check_fixture("seed-proof-fake.bin"), Err(Refusal::Kind));
    }

    // A composite receipt of the program is longer than `MAX_PROOF_BYTES`, so
    // `verify` refuses it by its size. With a higher limit the kind refuses it.
    #[test]
    fn composite_receipt_is_refused_by_its_kind() {
        let proof = fixture("seed-proof-composite.bin");
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Size)
        );
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, 2 * MAX_PROOF_BYTES),
            Err(Refusal::Kind)
        );
    }

    #[test]
    fn groth16_receipt_is_refused_by_its_kind() {
        assert_eq!(check_fixture("seed-proof-groth16.bin"), Err(Refusal::Kind));
    }

    #[test]
    fn non_zero_exit_code_is_refused() {
        assert_eq!(
            check_fixture("seed-proof-exit-code.bin"),
            Err(Refusal::ExitCode)
        );
    }

    #[test]
    fn output_of_another_length_is_refused() {
        let mut receipt: Receipt = bincode::deserialize(&fixture(SECP256K1_SEED)).unwrap();
        receipt.journal.bytes.push(0);
        let proof = bincode::serialize(&receipt).unwrap();
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Journal)
        );
    }

    #[test]
    fn length_prefix_over_the_limit_is_refused_by_the_decode() {
        // A succinct receipt whose seal claims 2^62 words.
        let mut proof = vec![0u8; 76];
        proof[..4].copy_from_slice(&SUCCINCT_VARIANT.to_le_bytes());
        proof[4..12].copy_from_slice(&(1u64 << 62).to_le_bytes());
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Decode)
        );
    }

    #[test]
    fn succinct_variant_is_the_first_bytes_of_a_succinct_receipt() {
        let receipt: Receipt = bincode::deserialize(&fixture(SECP256K1_SEED)).unwrap();
        assert!(matches!(receipt.inner, InnerReceipt::Succinct(_)));
        assert_eq!(
            bincode::serialize(&receipt).unwrap()[..4],
            SUCCINCT_VARIANT.to_le_bytes()
        );
    }

    /// A proof of `MAX_PROOF_BYTES` bytes that is a composite receipt with no
    /// segment and one assumption receipt, which is such a receipt again, as
    /// deep as the bytes allow: 20 bytes for each level.
    fn nested_composite_receipts() -> Vec<u8> {
        let mut level = Vec::new();
        level.extend_from_slice(&0u32.to_le_bytes()); // the composite variant
        level.extend_from_slice(&0u64.to_le_bytes()); // no segment
        level.extend_from_slice(&1u64.to_le_bytes()); // one assumption receipt
        let mut proof = level.repeat(MAX_PROOF_BYTES / level.len());
        proof.resize(MAX_PROOF_BYTES, 0);
        proof
    }

    // The decode of these bytes calls itself once for each level. On the
    // 8 MiB stack that the server gives the verifier it overflows the stack,
    // and a stack overflow ends the process: `no_panic` does not catch it.
    #[test]
    fn nested_composite_receipts_are_refused_before_the_decode() {
        let proof = nested_composite_receipts();
        let answer = std::thread::Builder::new()
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let mut account = [0u8; 20];
                let read = read_account(&proof, &mut account);
                let verified = verify(&proof, &SECP256K1_SEED_BINDING, &mut account);
                (
                    decode(&proof, MAX_PROOF_BYTES).err(),
                    read,
                    verified,
                    account,
                )
            })
            .unwrap()
            .join()
            .unwrap();
        assert_eq!(answer, (Some(Refusal::Kind), false, false, [0u8; 20]));
    }

    #[test]
    fn empty_proof_is_refused_by_its_size() {
        assert_eq!(
            check(&[], &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Size)
        );
    }

    // The decoder ignores bytes after the receipt, so a padded proof shows on
    // which side of the limit the check still decodes.
    #[test]
    fn proof_of_the_limit_is_decoded_and_one_byte_more_is_not() {
        let mut proof = fixture(SECP256K1_SEED);
        proof.resize(MAX_PROOF_BYTES, 0);
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Ok(SECP256K1_SEED_ACCOUNT)
        );
        proof.push(0);
        assert_eq!(
            check(&proof, &SECP256K1_SEED_BINDING, MAX_PROOF_BYTES),
            Err(Refusal::Size)
        );
    }

    #[test]
    fn panic_becomes_none() {
        assert_eq!(no_panic(|| -> u8 { panic!("expected by this test") }), None);
        assert_eq!(no_panic(|| 7), Some(7));
    }

    // A proof with a changed seal still names its account: `read_account`
    // says what a proof claims, and only `verify` says that the claim holds.
    #[test]
    fn read_account_gives_the_account_and_checks_no_seal() {
        let mut proof = fixture(SECP256K1_SEED);
        let mut account = [0u8; 20];
        assert!(read_account(&proof, &mut account));
        assert_eq!(account, SECP256K1_SEED_ACCOUNT);

        proof[100] ^= 1;
        let mut claimed = [0u8; 20];
        assert!(read_account(&proof, &mut claimed));
        assert_eq!(claimed, SECP256K1_SEED_ACCOUNT);
        assert!(!verify(&proof, &SECP256K1_SEED_BINDING, &mut [0u8; 20]));
    }

    #[test]
    fn read_account_refuses_what_decode_refuses() {
        let mut account = [0u8; 20];
        assert!(!read_account(&fixture(SECP256K1_SEED), &mut [0u8; 21]));
        for name in [
            "seed-proof-fake.bin",
            "seed-proof-composite.bin",
            "seed-proof-groth16.bin",
            "seed-proof-exit-code.bin",
        ] {
            assert!(!read_account(&fixture(name), &mut account), "{name}");
        }
        assert!(!read_account(&[], &mut account));
        assert_eq!(account, [0u8; 20]);
    }

    #[test]
    fn verify_writes_the_account_only_when_it_accepts() {
        let proof = fixture(SECP256K1_SEED);
        let mut account = [0u8; 20];
        assert!(!verify(&proof, &SECP256K1_SEED_BINDING[..31], &mut account));
        assert!(!verify(&proof, &SECP256K1_SEED_BINDING, &mut [0u8; 21]));
        assert!(!verify(&proof[1..], &SECP256K1_SEED_BINDING, &mut account));
        assert_eq!(account, [0u8; 20]);

        assert!(verify(&proof, &SECP256K1_SEED_BINDING, &mut account));
        assert_eq!(account, SECP256K1_SEED_ACCOUNT);
    }
}
