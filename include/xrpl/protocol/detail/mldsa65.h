#pragma once

/*
 * ML-DSA-65 (FIPS 204) on the pinned pq-crystals reference code compiled with
 * DILITHIUM_MODE=3: the pure variant with an empty context. The functions are
 * written in C, in src/libxrpl/protocol/detail/mldsa65_keys.c, the one file
 * that is compiled with the mode 3 parameters. This header needs no
 * DILITHIUM_MODE, so a file bound to another mode can include it.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Size in bytes of an ML-DSA-65 public key: rho and the packed t1.
 */
#define XRPL_MLDSA65_PUBLIC_KEY_BYTES 1952

/**
 * Size in bytes of an ML-DSA-65 secret key: rho, K, tr, s1, s2 and t0.
 */
#define XRPL_MLDSA65_SECRET_KEY_BYTES 4032

/**
 * Size in bytes of an ML-DSA-65 signature.
 */
#define XRPL_MLDSA65_SIGNATURE_BYTES 3309

/**
 * Size in bytes of the seed xi of ML-DSA.KeyGen_internal.
 */
#define XRPL_MLDSA65_SEED_BYTES 32

/**
 * Generate an ML-DSA-65 key pair from a seed, as FIPS 204
 * ML-DSA.KeyGen_internal(xi) does. The same seed always gives the same key
 * pair.
 *
 * @param pk receives XRPL_MLDSA65_PUBLIC_KEY_BYTES bytes
 * @param sk receives XRPL_MLDSA65_SECRET_KEY_BYTES bytes
 * @param xi XRPL_MLDSA65_SEED_BYTES bytes
 */
void
xrpl_mldsa65_keypair_from_seed(uint8_t* pk, uint8_t* sk, uint8_t const* xi);

/**
 * Sign a message with an ML-DSA-65 secret key and an empty context. Signing
 * is hedged: it draws 32 bytes from randombytes, so two signatures of one
 * message differ.
 *
 * @param sig receives XRPL_MLDSA65_SIGNATURE_BYTES bytes
 * @param m the message
 * @param mlen the number of message bytes
 * @param sk XRPL_MLDSA65_SECRET_KEY_BYTES bytes
 * @return 0 on success, -1 if the signature is not
 *     XRPL_MLDSA65_SIGNATURE_BYTES bytes
 */
int
xrpl_mldsa65_sign(uint8_t* sig, uint8_t const* m, size_t mlen, uint8_t const* sk);

/**
 * Verify an ML-DSA-65 signature on a message with an empty context.
 *
 * @param sig the signature
 * @param siglen the number of signature bytes
 * @param m the message
 * @param mlen the number of message bytes
 * @param pk XRPL_MLDSA65_PUBLIC_KEY_BYTES bytes
 * @return 0 if the signature verifies, -1 if it does not or siglen is not
 *     XRPL_MLDSA65_SIGNATURE_BYTES
 */
int
xrpl_mldsa65_verify(
    uint8_t const* sig,
    size_t siglen,
    uint8_t const* m,
    size_t mlen,
    uint8_t const* pk);

/**
 * Compute the public key of an ML-DSA-65 secret key: t1 of
 * Power2Round(A s1 + s2), packed with the secret key's rho.
 *
 * @param pk receives XRPL_MLDSA65_PUBLIC_KEY_BYTES bytes
 * @param sk XRPL_MLDSA65_SECRET_KEY_BYTES bytes
 * @return 0 on success, -1 if the secret key's tr is not H(pk, 64), as
 *     FIPS 204 Algorithm 6 line 9 makes it
 */
int
xrpl_mldsa65_public_from_secret(uint8_t* pk, uint8_t const* sk);

#ifdef __cplusplus
}
#endif
