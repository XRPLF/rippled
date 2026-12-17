//! The statement of ConfidentialMPTMigrate: "I know the ElGamal private key and
//! the amounts of the stored EC spending and inbox ciphertexts, and the new
//! Lether ciphertext is an honest encryption of their sum to the two keys."
//!
//! Input, one byte string of `INPUT_BYTES` bytes: the public part, then the
//! secret part.
//!   public (28,357 bytes, the bytes that the binding hashes after its domain):
//!     context 32; stored sfHolderEncryptionKey 33; stored
//!     sfConfidentialBalanceSpending 66; stored sfConfidentialBalanceInbox 66;
//!     new sfHolderEncryptionKey 8,800; sfIssuerEncryptionKey 8,800;
//!     sfHolderEncryptedAmount 10,208 (c, then v_holder);
//!     sfIssuerEncryptedAmount 352 (v_issuer).
//!   secret (3,568 bytes): x 32, big-endian; m_s 8 and m_i 8, little-endian;
//!     r 25 x 64, e_u 28 x 64 and y 2 x 64 coefficients, one signed byte each.
//! Output (the journal): the 32-byte binding, SHA-256 of `DOMAIN` then the
//! public part. A check that does not hold ends the program with a panic, so
//! no receipt exists for that input.
#![cfg_attr(coverage_nightly, feature(coverage_attribute))]
#![no_main]

mod lether_a_0;
mod lether_a_1;

use k256::{
    elliptic_curve::{
        sec1::{FromEncodedPoint, ToEncodedPoint},
        Field, PrimeField,
    },
    AffinePoint, EncodedPoint, ProjectivePoint, Scalar,
};
use risc0_zkvm::{
    guest::env,
    sha::{Impl, Sha256},
};
use std::io::Read;

risc0_zkvm::guest::entry!(main);

/// The 30 ASCII bytes that start the binding's hash input.
const DOMAIN: &[u8; 30] = b"XRPL-ConfidentialMPTMigrate-v1";

/// LETHER_D, LETHER_M, LETHER_N, LETHER_Q and LETHER_T of lether.h.
const D: usize = 64;
const M: usize = 28;
const N: usize = 25;
const Q: i64 = 8_796_093_022_933;
const T: i64 = 23;
/// lether_delta(): round(q / (2t + 2)), half away from zero.
const DELTA: i64 = (2 * Q + (2 * T + 2)) / (2 * (2 * T + 2));
/// The largest amount of a lattice balance (kLatticeMaxAmount).
const MAX_AMOUNT: u64 = u32::MAX as u64;

/// Bytes of one polynomial on the ledger: 64 coefficients of 44 bits.
const POLY_BYTES: usize = 352;
const EC_POINT_BYTES: usize = 33;
const EC_CIPHERTEXT_BYTES: usize = 2 * EC_POINT_BYTES;
const KEY_BYTES: usize = N * POLY_BYTES;

const CONTEXT_AT: usize = 0;
const OLD_KEY_AT: usize = CONTEXT_AT + 32;
const SPENDING_AT: usize = OLD_KEY_AT + EC_POINT_BYTES;
const INBOX_AT: usize = SPENDING_AT + EC_CIPHERTEXT_BYTES;
const HOLDER_KEY_AT: usize = INBOX_AT + EC_CIPHERTEXT_BYTES;
const ISSUER_KEY_AT: usize = HOLDER_KEY_AT + KEY_BYTES;
const C_AT: usize = ISSUER_KEY_AT + KEY_BYTES;
const V_HOLDER_AT: usize = C_AT + M * POLY_BYTES;
const V_ISSUER_AT: usize = V_HOLDER_AT + POLY_BYTES;
const PUBLIC_BYTES: usize = V_ISSUER_AT + POLY_BYTES;

const X_AT: usize = PUBLIC_BYTES;
const M_S_AT: usize = X_AT + 32;
const M_I_AT: usize = M_S_AT + 8;
const R_AT: usize = M_I_AT + 8;
const E_U_AT: usize = R_AT + N * D;
const Y_AT: usize = E_U_AT + M * D;
const INPUT_BYTES: usize = Y_AT + 2 * D;

type Poly = [i64; D];

/// Reads one polynomial: 64 coefficients of 44 bits, packed little-endian.
/// Panics when a coefficient is not below q, as the ledger's `unpack` refuses it.
fn unpack(bytes: &[u8]) -> Poly {
    const MASK: u64 = (1 << 44) - 1;
    let mut out = [0i64; D];
    // Two coefficients fill 11 bytes.
    for (pair, chunk) in bytes[..POLY_BYTES].chunks_exact(11).enumerate() {
        let mut low = [0u8; 8];
        low[..6].copy_from_slice(&chunk[..6]);
        let mut high = [0u8; 8];
        high[..6].copy_from_slice(&chunk[5..]);
        let first = u64::from_le_bytes(low) & MASK;
        let second = u64::from_le_bytes(high) >> 4;
        assert!(
            first < Q as u64 && second < Q as u64,
            "a coefficient is not below q"
        );
        out[2 * pair] = first as i64;
        out[2 * pair + 1] = second as i64;
    }
    out
}

/// Reads `count` polynomials of one signed byte for each coefficient. Panics
/// with `what` when a coefficient is not -1, 0 or 1.
fn ternary<'a>(bytes: &'a [u8], count: usize, what: &str) -> &'a [i8] {
    let bytes = &bytes[..count * D];
    assert!(
        bytes.iter().all(|&b| b == 0 || b == 1 || b == 0xFF),
        "{what} has a coefficient that is not -1, 0 or 1"
    );
    // SAFETY: u8 and i8 have the same size and alignment.
    unsafe { core::slice::from_raw_parts(bytes.as_ptr().cast::<i8>(), bytes.len()) }
}

/// acc += a s in Z[x], with no reduction by x^64 + 1: acc holds the 127
/// coefficients of the product. s is ternary, so each step is an addition or a
/// subtraction of a.
#[inline(always)]
fn mul_acc(acc: &mut [i64; 2 * D], a: &[i64], s: &[i8]) {
    let a: &[i64; D] = a.try_into().unwrap();
    for b in 0..D {
        let window: &mut [i64; D] = (&mut acc[b..b + D]).try_into().unwrap();
        match s[b] {
            1 => {
                for k in 0..D {
                    window[k] += a[k];
                }
            }
            -1 => {
                for k in 0..D {
                    window[k] -= a[k];
                }
            }
            _ => {}
        }
    }
}

/// Reduces acc by x^64 + 1, adds `extra`, and gives each coefficient in [0, q).
fn fold(acc: &[i64; 2 * D], extra: impl Fn(usize) -> i64) -> Poly {
    let mut out = [0i64; D];
    for k in 0..D {
        out[k] = (acc[k] - acc[k + D] + extra(k)).rem_euclid(Q);
    }
    out
}

/// Polynomial (i, j) of the Lether constant A (`lether_pp_A`): 64 centred coefficients.
fn a(i: usize, j: usize) -> &'static [i64] {
    let (half, row) = if i < M / 2 {
        (&lether_a_0::A, i)
    } else {
        (&lether_a_1::A, i - M / 2)
    };
    &half[(row * N + j) * D..][..D]
}

/// Decodes a compressed secp256k1 point. Panics with `what` when the bytes are
/// not a compressed point on the curve.
fn point(bytes: &[u8], what: &str) -> ProjectivePoint {
    assert!(
        bytes[0] == 2 || bytes[0] == 3,
        "{what} is not a compressed point"
    );
    let encoded = EncodedPoint::from_bytes(bytes)
        .unwrap_or_else(|_| panic!("{what} is not a compressed point"));
    let affine = Option::<AffinePoint>::from(AffinePoint::from_encoded_point(&encoded))
        .unwrap_or_else(|| panic!("{what} is not on the curve"));
    ProjectivePoint::from(affine)
}

/// The compressed form of a point; 33 zero bytes for the identity, which no
/// stored component equals.
fn compressed(point: &ProjectivePoint) -> [u8; EC_POINT_BYTES] {
    let mut out = [0u8; EC_POINT_BYTES];
    let encoded = point.to_affine().to_encoded_point(true);
    if encoded.as_bytes().len() == EC_POINT_BYTES {
        out.copy_from_slice(encoded.as_bytes());
    }
    out
}

/// Checks that the ElGamal ciphertext (c1, c2) holds `amount` under the private
/// key x: c2 = amount G + x c1. For the amount 0 the term amount G is the
/// identity, so the check is c2 = x c1.
fn holds(ciphertext: &[u8], x: &Scalar, amount: u64, what: &str) -> bool {
    let c1 = point(&ciphertext[..EC_POINT_BYTES], what);
    let mut expected = c1 * x;
    if amount != 0 {
        expected += ProjectivePoint::GENERATOR * Scalar::from(amount);
    }
    compressed(&expected) == ciphertext[EC_POINT_BYTES..EC_CIPHERTEXT_BYTES]
}

fn main() {
    let mut input = Vec::new();
    env::stdin().read_to_end(&mut input).expect("read input");
    assert!(input.len() == INPUT_BYTES, "wrong input length");

    // 1. The private key x is the key of the stored sfHolderEncryptionKey.
    let x_bytes: [u8; 32] = input[X_AT..M_S_AT].try_into().unwrap();
    let x = Option::<Scalar>::from(Scalar::from_repr(x_bytes.into()))
        .expect("x is not a scalar below the group order");
    assert!(!bool::from(x.is_zero()), "x is zero");
    assert!(
        compressed(&(ProjectivePoint::GENERATOR * x)) == input[OLD_KEY_AT..SPENDING_AT],
        "x G is not the stored holder key"
    );

    // 2. The two stored ciphertexts hold m_s and m_i.
    let m_s = u64::from_le_bytes(input[M_S_AT..M_I_AT].try_into().unwrap());
    let m_i = u64::from_le_bytes(input[M_I_AT..R_AT].try_into().unwrap());
    assert!(
        holds(&input[SPENDING_AT..INBOX_AT], &x, m_s, "spending c1"),
        "the spending ciphertext does not hold m_s"
    );
    assert!(
        holds(&input[INBOX_AT..HOLDER_KEY_AT], &x, m_i, "inbox c1"),
        "the inbox ciphertext does not hold m_i"
    );

    // 3. The amount that moves.
    let m = m_s.checked_add(m_i).expect("m_s + m_i is above 2^64 - 1");
    assert!(m <= MAX_AMOUNT, "m is above 2^32 - 1");

    // 4. Honest noise.
    let r = ternary(&input[R_AT..], N, "r");
    let e_u = ternary(&input[E_U_AT..], M, "e_u");
    let y = ternary(&input[Y_AT..], 2, "y");

    // 5. The balance message of m: bit k of m plus t for k < 32, and t for
    //    each other coefficient. DELTA times it is added to each v.
    let scaled_message = |k: usize| DELTA * (T + if k < 32 { ((m >> k) & 1) as i64 } else { 0 });

    // 6. c = A r + e_u.
    for i in 0..M {
        let mut acc = [0i64; 2 * D];
        for j in 0..N {
            mul_acc(&mut acc, a(i, j), &r[j * D..][..D]);
        }
        let row = fold(&acc, |k| e_u[i * D + k] as i64);
        assert!(
            row == unpack(&input[C_AT + i * POLY_BYTES..]),
            "c is not A r + e_u"
        );
    }

    // 7. v = <b, r> + y + DELTA message, for the holder's key and the issuer's.
    for (part, key_at, v_at, what) in [
        (
            0,
            HOLDER_KEY_AT,
            V_HOLDER_AT,
            "v_holder is not <b_holder, r> + y_0 + DELTA message",
        ),
        (
            1,
            ISSUER_KEY_AT,
            V_ISSUER_AT,
            "v_issuer is not <b_issuer, r> + y_1 + DELTA message",
        ),
    ] {
        let mut acc = [0i64; 2 * D];
        for j in 0..N {
            let b = unpack(&input[key_at + j * POLY_BYTES..]);
            mul_acc(&mut acc, &b, &r[j * D..][..D]);
        }
        let v = fold(&acc, |k| y[part * D + k] as i64 + scaled_message(k));
        assert!(v == unpack(&input[v_at..]), "{what}");
    }

    // 8. The binding: SHA-256 of the domain and the public part.
    let mut bound = Vec::with_capacity(DOMAIN.len() + PUBLIC_BYTES);
    bound.extend_from_slice(DOMAIN);
    bound.extend_from_slice(&input[..PUBLIC_BYTES]);
    env::commit_slice(Impl::hash_bytes(&bound).as_bytes());
}
