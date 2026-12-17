//! The statement of QuantumRecover: "I know a witness whose XRPL derivation gives
//! the AccountID `a`, and I bind this proof to the 32 bytes `b`."
//!
//! Private input: one form byte, the witness, then the 32-byte binding.
//!   form 0: a 16-byte family seed, secp256k1 derivation;
//!   form 1: a 16-byte family seed, Ed25519 derivation;
//!   form 2: a 32-byte Ed25519 secret that came from no seed.
//! Public output (the journal): `a` (20 bytes) then `b` (32 bytes), 52 bytes.
//! The form and the witness are not written to the journal.
#![no_main]
#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

use curve25519_dalek::{scalar::clamp_integer, EdwardsPoint, Scalar};
use k256::{
    elliptic_curve::{sec1::ToEncodedPoint, Field, PrimeField},
    ProjectivePoint, Scalar as K256Scalar,
};
use ripemd::Ripemd160;
use risc0_zkvm::guest::env;
use sha2::{Digest, Sha256, Sha512};
use std::io::Read;

risc0_zkvm::guest::entry!(main);

fn sha512_half(parts: &[&[u8]]) -> [u8; 32] {
    let mut hasher = Sha512::new();
    for part in parts {
        hasher.update(part);
    }
    let mut out = [0u8; 32];
    out.copy_from_slice(&hasher.finalize()[..32]);
    out
}

/// The first SHA-512-half of `prefix` and a 4-byte big-endian counter that is a
/// valid secp256k1 secret (not zero, less than the group order).
fn secp256k1_scalar(prefix: &[&[u8]]) -> K256Scalar {
    let mut counter = 0u32;
    loop {
        let mut parts = prefix.to_vec();
        let counter_bytes = counter.to_be_bytes();
        parts.push(&counter_bytes);
        let candidate = sha512_half(&parts);
        if let Some(scalar) = Option::<K256Scalar>::from(K256Scalar::from_repr(candidate.into())) {
            if !bool::from(scalar.is_zero()) {
                return scalar;
            }
        }
        counter += 1;
    }
}

fn secp256k1_public(secret: &K256Scalar) -> [u8; 33] {
    let point = (ProjectivePoint::GENERATOR * secret).to_affine().to_encoded_point(true);
    let mut out = [0u8; 33];
    out.copy_from_slice(point.as_bytes());
    out
}

/// The account public key of a family seed, ordinal 0.
fn secp256k1_from_seed(seed: &[u8; 16]) -> [u8; 33] {
    let root = secp256k1_scalar(&[seed]);
    let root_public = secp256k1_public(&root);
    let tweak = secp256k1_scalar(&[&root_public, &0u32.to_be_bytes()]);
    let secret = root + tweak;
    assert!(!bool::from(secret.is_zero()), "account secret is zero");
    secp256k1_public(&secret)
}

/// The XRPL form of an Ed25519 public key: 0xED then the 32 key bytes.
fn ed25519_public(secret: &[u8; 32]) -> [u8; 33] {
    let mut scalar_bytes = [0u8; 32];
    scalar_bytes.copy_from_slice(&Sha512::digest(secret)[..32]);
    let scalar = Scalar::from_bytes_mod_order(clamp_integer(scalar_bytes));
    let point = EdwardsPoint::mul_base(&scalar).compress();
    let mut out = [0u8; 33];
    out[0] = 0xED;
    out[1..].copy_from_slice(point.as_bytes());
    out
}

fn account_id(public_key: &[u8; 33]) -> [u8; 20] {
    let mut out = [0u8; 20];
    out.copy_from_slice(&Ripemd160::digest(Sha256::digest(public_key)));
    out
}

fn main() {
    let mut input = Vec::new();
    env::stdin().read_to_end(&mut input).expect("read input");
    assert!(!input.is_empty(), "empty input");
    let (form, rest) = (input[0], &input[1..]);
    let witness_len = match form {
        0 | 1 => 16,
        2 => 32,
        _ => panic!("unknown witness form"),
    };
    assert!(rest.len() == witness_len + 32, "wrong input length");
    let (witness, binding) = rest.split_at(witness_len);

    let public_key = match form {
        0 => secp256k1_from_seed(witness.try_into().unwrap()),
        1 => ed25519_public(&sha512_half(&[witness])),
        _ => ed25519_public(witness.try_into().unwrap()),
    };

    env::commit_slice(&account_id(&public_key));
    env::commit_slice(binding);
}
