#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

//! The SHRINCS operations of xrpld's SHRINCS key row, over shrincs-rs.
//!
//! Every signature is made with an empty context. xrpld signs only on the
//! stateless path: it holds no counter, so it never passes one. The
//! validator-keys tool signs on the stateful path with a counter it keeps.

#[cxx::bridge(namespace = "rs::shrincs")]
mod ffi {
    extern "Rust" {
        /// Writes the 82-byte secret key of a 48-byte seed and a 2-byte tree
        /// structure (shape, depth) to `secret_key`. Returns false, and writes
        /// nothing, for an input of another size, a structure the draft does
        /// not define, or a tree of more than 2^16 leaves.
        fn keygen(seed: &[u8], structure: &[u8], secret_key: &mut [u8]) -> bool;

        /// Writes the 5,777-byte stateless signature of `message` under an
        /// 82-byte secret key to `signature`. Deterministic: no random bytes
        /// are added. Returns false, and writes nothing, for an input of
        /// another size or a secret key whose structure bytes are invalid.
        fn sign_stateless(message: &[u8], secret_key: &[u8], signature: &mut [u8]) -> bool;

        /// Writes the stateful signature of `message` under an 82-byte secret
        /// key at `counter` to the front of `signature`, and returns its size.
        /// Deterministic. Returns 0, and writes nothing, for an input of
        /// another size, a secret key whose structure bytes are invalid, a
        /// counter that selects no leaf of the tree, or a buffer too small.
        /// The caller owns the counter: one used twice lets anyone who sees
        /// both signatures forge.
        fn sign_stateful(
            message: &[u8],
            secret_key: &[u8],
            counter: u64,
            signature: &mut [u8],
        ) -> usize;

        /// Checks a signature of either path on `message` under a 48-byte
        /// public key. False for a public key of another size.
        fn verify(message: &[u8], signature: &[u8], public_key: &[u8]) -> bool;
    }
}

const SEED_SIZE: usize = 48;
const STRUCTURE_SIZE: usize = 2;
/// The first byte of a stateless signature.
const STATELESS_TAG: u8 = 255;

fn keygen(seed: &[u8], structure: &[u8], secret_key: &mut [u8]) -> bool {
    let (Ok(seed), Ok(structure)) = (
        <&[u8; SEED_SIZE]>::try_from(seed),
        <[u8; STRUCTURE_SIZE]>::try_from(structure),
    ) else {
        return false;
    };
    let Ok(structure) = shrincs::Structure::from_bytes(structure) else {
        return false;
    };
    if secret_key.len() != core::mem::size_of::<shrincs::SecretKey>() {
        return false;
    }
    let Ok((mut generated, _)) = shrincs::keygen(seed, structure) else {
        return false;
    };
    secret_key.copy_from_slice(&generated);
    erase(&mut generated);
    true
}

fn sign_stateless(message: &[u8], secret_key: &[u8], signature: &mut [u8]) -> bool {
    let Ok(secret_key) = <&shrincs::SecretKey>::try_from(secret_key) else {
        return false;
    };
    match shrincs::sign(message, b"", secret_key, None, None) {
        Ok(sig) if sig.len() == signature.len() => {
            signature.copy_from_slice(&sig);
            true
        }
        _ => false,
    }
}

fn sign_stateful(message: &[u8], secret_key: &[u8], counter: u64, signature: &mut [u8]) -> usize {
    let Ok(secret_key) = <&shrincs::SecretKey>::try_from(secret_key) else {
        return 0;
    };
    match shrincs::sign(message, b"", secret_key, Some(counter), None) {
        // shrincs::sign signs stateless when the counter selects no leaf; a
        // stateless signature starts with the byte 255.
        Ok(sig) if sig.first() != Some(&STATELESS_TAG) && sig.len() <= signature.len() => {
            signature[..sig.len()].copy_from_slice(&sig);
            sig.len()
        }
        _ => 0,
    }
}

fn verify(message: &[u8], signature: &[u8], public_key: &[u8]) -> bool {
    let Ok(public_key) = <&shrincs::PublicKey>::try_from(public_key) else {
        return false;
    };
    shrincs::verify(message, signature, b"", public_key)
}

// Overwrites secret bytes with volatile writes, which the compiler may not remove.
fn erase(bytes: &mut [u8]) {
    for byte in bytes.iter_mut() {
        // SAFETY: `byte` is a valid, aligned, exclusive reference.
        unsafe { core::ptr::write_volatile(byte, 0) };
    }
}
