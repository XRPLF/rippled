#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

//! The receipt check of ConfidentialMPTMigrate.
//!
//! The receipt is a RISC Zero succinct receipt of the program in `guest`. That
//! program checks that a new Lether ciphertext holds the amount of the stored
//! EC-ElGamal spending and inbox ciphertexts, and writes the binding of the
//! transaction as its only output.

use bincode::Options;
use risc0_zkvm::{
    ExitCode, Receipt, SuccinctReceiptVerifierParameters, VerifierContext, sha::Digest,
};

#[cxx::bridge(namespace = "rs::migrate")]
mod ffi {
    extern "Rust" {
        /// Checks a serialized succinct receipt of the program in `guest`
        /// against a 32-byte binding. False for a receipt of another length,
        /// another kind, another program or another binding, and for a
        /// binding that is not 32 bytes.
        fn verify(receipt: &[u8], binding: &[u8]) -> bool;
    }
}

/// The image ID of the program in `guest`: the hash of its RISC-V binary,
/// built by `risc0-build` 3.0.8 with the RISC Zero Rust toolchain 1.97.0. A
/// change of the program, of its `Cargo.lock` or of that toolchain gives
/// another ID.
const IMAGE_ID: [u8; 32] = [
    0x6b, 0xad, 0x08, 0x94, 0x81, 0x5e, 0x8f, 0xd6, 0xac, 0x79, 0x38, 0x8a, 0x59, 0x77, 0xa5, 0xc8,
    0x22, 0x8c, 0x67, 0xe6, 0x71, 0x51, 0x5c, 0x3b, 0x4c, 0x6b, 0xdf, 0x29, 0x94, 0xe3, 0xcc, 0x6b,
];

/// The length of each serialized receipt of the program
/// (`kMigrateReceiptLength` in `Protocol.h`).
const RECEIPT_BYTES: usize = 223_290;

/// The first bytes of each serialized succinct receipt: the index of
/// `InnerReceipt::Succinct`, as `bincode` writes it with a fixed width.
const SUCCINCT_KIND: [u8; 4] = 1u32.to_le_bytes();

/// The length of the binding, the program's only output.
const BINDING_BYTES: usize = 32;

fn check(receipt: &[u8], binding: &[u8]) -> bool {
    // Another length is refused before any decode.
    if receipt.len() != RECEIPT_BYTES || binding.len() != BINDING_BYTES {
        return false;
    }
    // Only a succinct receipt is decoded. A composite receipt can hold
    // composite receipts to any depth, and `bincode` has no depth limit, so
    // its decode can use more stack than the thread has.
    if !receipt.starts_with(&SUCCINCT_KIND) {
        return false;
    }
    // The encoding of `bincode::serialize`, with a byte limit so that a length
    // prefix cannot ask for more memory than the receipt holds, and with no
    // bytes left after the receipt.
    let Ok(receipt) = bincode::DefaultOptions::new()
        .with_fixint_encoding()
        .reject_trailing_bytes()
        .with_limit(RECEIPT_BYTES as u64)
        .deserialize::<Receipt>(receipt)
    else {
        return false;
    };
    if receipt.journal.bytes != binding {
        return false;
    }
    let Ok(claim) = receipt.claim() else {
        return false;
    };
    if !matches!(claim.as_value(), Ok(claim) if claim.exit_code == ExitCode::Halted(0)) {
        return false;
    }
    // `VerifierContext::default()` reads the environment variable
    // `RISC0_DEV_MODE`. This context does not read the environment, and it
    // holds the parameters of the succinct receipt only, so no other receipt
    // kind verifies.
    let context = VerifierContext::empty()
        .with_suites(VerifierContext::default_hash_suites())
        .with_succinct_verifier_parameters(SuccinctReceiptVerifierParameters::default());
    receipt
        .verify_with_context(&context, Digest::from(IMAGE_ID))
        .is_ok()
}

/// A panic must not cross into C++, where it ends the process.
fn verify(receipt: &[u8], binding: &[u8]) -> bool {
    std::panic::catch_unwind(|| check(receipt, binding)).unwrap_or(false)
}
