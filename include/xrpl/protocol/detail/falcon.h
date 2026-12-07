#pragma once

/*
 * Falcon-512 key functions that the PQClean API in
 * <pqclean_falcon-padded-512_clean/api.h> does not offer. They are written in
 * C, in src/libxrpl/protocol/detail/falcon_keys.c, because they use PQClean's
 * internal header.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Size in bytes of a Falcon-512 public key: the header byte 0x09 and h.
 */
#define XRPL_FALCON_PUBLIC_KEY_BYTES 897

/**
 * Size in bytes of a Falcon-512 secret key: the header byte 0x59, f, g and F.
 */
#define XRPL_FALCON_SECRET_KEY_BYTES 1281

/**
 * Size in bytes of a padded Falcon-512 signature: the header byte 0x39, the
 * 40-byte nonce and the compressed s2 padded with zero bytes.
 */
#define XRPL_FALCON_SIGNATURE_BYTES 666

/**
 * Generate a Falcon-512 key pair from a seed.
 *
 * The keygen seed is the first 48 bytes of SHAKE256 of the seed bytes.
 * Falcon's key generation then runs on it as PQClean's crypto_sign_keypair
 * runs on the 48 bytes it draws from randombytes, so a Falcon library that
 * takes that 48-byte seed gives the same key pair, and the same seed always
 * gives the same key pair.
 *
 * @param pk receives XRPL_FALCON_PUBLIC_KEY_BYTES bytes
 * @param sk receives XRPL_FALCON_SECRET_KEY_BYTES bytes
 * @param seed the seed bytes
 * @param seedLen the number of seed bytes
 * @return 0 on success, -1 if a key does not encode
 */
int
xrpl_falcon_keypair_from_seed(uint8_t* pk, uint8_t* sk, uint8_t const* seed, size_t seedLen);

/**
 * Compute the public key of a Falcon-512 secret key.
 *
 * The secret key must decode completely, the G that f G - g F = q gives
 * modulo q must have coefficients in [-127, 127], and f must be invertible
 * modulo q, so that h = g / f mod q exists. The equation is not checked over
 * the integers.
 *
 * @param pk receives XRPL_FALCON_PUBLIC_KEY_BYTES bytes
 * @param sk XRPL_FALCON_SECRET_KEY_BYTES bytes
 * @return 0 on success, -1 if sk is not a Falcon-512 secret key
 */
int
xrpl_falcon_public_from_secret(uint8_t* pk, uint8_t const* sk);

#ifdef __cplusplus
}
#endif
