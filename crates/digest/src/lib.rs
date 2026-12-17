#![cfg_attr(coverage_nightly, feature(coverage_attribute))]
//! SHA-256 and SHA-512 compression functions for the C++ hashers in
//! `src/libxrpl/protocol/digest.cpp`.
//!
//! The C++ side keeps the state, the block buffer and the message length, and
//! does the padding. These functions only process complete blocks, with the
//! RustCrypto `sha2` kernels. Those select the hardware code for the CPU at run
//! time (SHA-NI and AVX2 on x86-64, the SHA2 and SHA512 extensions on ARMv8).

use core::slice;

/// Size in bytes of one SHA-256 block.
const SHA256_BLOCK: usize = 64;

/// Size in bytes of one SHA-512 block.
const SHA512_BLOCK: usize = 128;

/// Processes `count` complete 64-byte blocks with the SHA-256 compression
/// function and updates `state`.
///
/// # Safety
///
/// `state` must point to 8 writable `u32` words. If `count` is not zero,
/// `blocks` must point to `count * 64` readable bytes. The two areas must not
/// overlap.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn xrpl_sha256_compress(state: *mut u32, blocks: *const u8, count: usize) {
    if count == 0 {
        return;
    }
    // SAFETY: the caller guarantees the sizes above, and `[u8; 64]` has an
    // alignment of 1, so any byte pointer is aligned for it.
    let (state, blocks) = unsafe {
        (
            &mut *state.cast::<[u32; 8]>(),
            slice::from_raw_parts(blocks.cast::<[u8; SHA256_BLOCK]>(), count),
        )
    };
    sha2::block_api::compress256(state, blocks);
}

/// Processes `count` complete 128-byte blocks with the SHA-512 compression
/// function and updates `state`.
///
/// # Safety
///
/// `state` must point to 8 writable `u64` words. If `count` is not zero,
/// `blocks` must point to `count * 128` readable bytes. The two areas must not
/// overlap.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn xrpl_sha512_compress(state: *mut u64, blocks: *const u8, count: usize) {
    if count == 0 {
        return;
    }
    // SAFETY: the caller guarantees the sizes above, and `[u8; 128]` has an
    // alignment of 1, so any byte pointer is aligned for it.
    let (state, blocks) = unsafe {
        (
            &mut *state.cast::<[u64; 8]>(),
            slice::from_raw_parts(blocks.cast::<[u8; SHA512_BLOCK]>(), count),
        )
    };
    sha2::block_api::compress512(state, blocks);
}

#[cfg(test)]
#[cfg_attr(coverage_nightly, coverage(off))]
mod tests {
    use super::*;

    const SHA256_INIT: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
        0x5be0cd19,
    ];

    const SHA512_INIT: [u64; 8] = [
        0x6a09e667f3bcc908,
        0xbb67ae8584caa73b,
        0x3c6ef372fe94f82b,
        0xa54ff53a5f1d36f1,
        0x510e527fade682d1,
        0x9b05688c2b3e6c1f,
        0x1f83d9abfb41bd6b,
        0x5be0cd19137e2179,
    ];

    /// One padded block that holds the message "abc".
    fn abc_block<const N: usize>() -> [u8; N] {
        let mut block = [0u8; N];
        block[..3].copy_from_slice(b"abc");
        block[3] = 0x80;
        block[N - 1] = 24; // The message length in bits.
        block
    }

    #[test]
    fn sha256_abc() {
        let mut state = SHA256_INIT;
        let block = abc_block::<SHA256_BLOCK>();
        unsafe { xrpl_sha256_compress(state.as_mut_ptr(), block.as_ptr(), 1) };
        assert_eq!(
            state,
            [
                0xba7816bf, 0x8f01cfea, 0x414140de, 0x5dae2223, 0xb00361a3, 0x96177a9c, 0xb410ff61,
                0xf20015ad,
            ]
        );
    }

    #[test]
    fn sha512_abc() {
        let mut state = SHA512_INIT;
        let block = abc_block::<SHA512_BLOCK>();
        unsafe { xrpl_sha512_compress(state.as_mut_ptr(), block.as_ptr(), 1) };
        assert_eq!(
            state,
            [
                0xddaf35a193617aba,
                0xcc417349ae204131,
                0x12e6fa4e89a97ea2,
                0x0a9eeee64b55d39a,
                0x2192992a274fc1a8,
                0x36ba3c23a3feebbd,
                0x454d4423643ce80e,
                0x2a9ac94fa54ca49f,
            ]
        );
    }

    #[test]
    fn zero_blocks_leave_the_state_unchanged() {
        let mut state256 = SHA256_INIT;
        unsafe { xrpl_sha256_compress(state256.as_mut_ptr(), core::ptr::null(), 0) };
        assert_eq!(state256, SHA256_INIT);

        let mut state512 = SHA512_INIT;
        unsafe { xrpl_sha512_compress(state512.as_mut_ptr(), core::ptr::null(), 0) };
        assert_eq!(state512, SHA512_INIT);
    }
}
