#include <xrpl/protocol/detail/mldsa65.h>

#include <fips202.h>
#include <packing.h>
#include <params.h>
#include <polyvec.h>
#include <sign.h>

#include <openssl/crypto.h>

#include <string.h>

#if DILITHIUM_MODE != 3
#error "mldsa65_keys.c is compiled with DILITHIUM_MODE=3"
#endif

_Static_assert(CRYPTO_PUBLICKEYBYTES == XRPL_MLDSA65_PUBLIC_KEY_BYTES,
               "ML-DSA-65 public key size mismatch");
_Static_assert(CRYPTO_SECRETKEYBYTES == XRPL_MLDSA65_SECRET_KEY_BYTES,
               "ML-DSA-65 secret key size mismatch");
_Static_assert(CRYPTO_BYTES == XRPL_MLDSA65_SIGNATURE_BYTES,
               "ML-DSA-65 signature size mismatch");
_Static_assert(SEEDBYTES == XRPL_MLDSA65_SEED_BYTES,
               "ML-DSA-65 seed size mismatch");

/* Computes t1 and t0 of Power2Round(A s1 + s2) and packs rho and t1 into pk. */
static void publicFromShortVectors(uint8_t *pk, polyveck *t0,
                                   uint8_t const *rho, polyvecl const *s1,
                                   polyveck const *s2)
{
  polyvecl mat[K];
  polyvecl s1hat;
  polyveck t1;

  polyvec_matrix_expand(mat, rho);

  s1hat = *s1;
  polyvecl_ntt(&s1hat);
  polyvec_matrix_pointwise_montgomery(&t1, mat, &s1hat);
  polyveck_reduce(&t1);
  polyveck_invntt_tomont(&t1);
  polyveck_add(&t1, &t1, s2);

  polyveck_caddq(&t1);
  polyveck_power2round(&t1, t0, &t1);
  pack_pk(pk, rho, &t1);

  OPENSSL_cleanse(&s1hat, sizeof s1hat);
  OPENSSL_cleanse(&t1, sizeof t1);
}

/* The steps of the library's crypto_sign_keypair, with xi in place of its
 * randombytes call. */
void xrpl_mldsa65_keypair_from_seed(uint8_t *pk, uint8_t *sk, uint8_t const *xi)
{
  uint8_t seedbuf[2 * SEEDBYTES + CRHBYTES];
  uint8_t tr[TRBYTES];
  uint8_t const *rho = seedbuf;
  uint8_t const *rhoprime = rho + SEEDBYTES;
  uint8_t const *key = rhoprime + CRHBYTES;
  polyvecl s1;
  polyveck s2;
  polyveck t0;

  memcpy(seedbuf, xi, SEEDBYTES);
  seedbuf[SEEDBYTES + 0] = K;
  seedbuf[SEEDBYTES + 1] = L;
  shake256(seedbuf, 2 * SEEDBYTES + CRHBYTES, seedbuf, SEEDBYTES + 2);

  polyvecl_uniform_eta(&s1, rhoprime, 0);
  polyveck_uniform_eta(&s2, rhoprime, L);

  publicFromShortVectors(pk, &t0, rho, &s1, &s2);

  shake256(tr, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
  pack_sk(sk, rho, tr, key, &t0, &s1, &s2);

  OPENSSL_cleanse(seedbuf, sizeof seedbuf);
  OPENSSL_cleanse(&s1, sizeof s1);
  OPENSSL_cleanse(&s2, sizeof s2);
  OPENSSL_cleanse(&t0, sizeof t0);
}

int xrpl_mldsa65_sign(uint8_t *sig, uint8_t const *m, size_t mlen,
                      uint8_t const *sk)
{
  size_t siglen = 0;

  if (crypto_sign_signature(sig, &siglen, m, mlen, NULL, 0, sk) != 0)
    return -1;
  return siglen == CRYPTO_BYTES ? 0 : -1;
}

int xrpl_mldsa65_verify(uint8_t const *sig, size_t siglen, uint8_t const *m,
                        size_t mlen, uint8_t const *pk)
{
  return crypto_sign_verify(sig, siglen, m, mlen, NULL, 0, pk);
}

int xrpl_mldsa65_public_from_secret(uint8_t *pk, uint8_t const *sk)
{
  uint8_t rho[SEEDBYTES];
  uint8_t tr[TRBYTES];
  uint8_t key[SEEDBYTES];
  uint8_t trOfPk[TRBYTES];
  polyvecl s1;
  polyveck s2;
  polyveck t0;
  int result = 0;

  unpack_sk(rho, tr, key, &t0, &s1, &s2, sk);
  publicFromShortVectors(pk, &t0, rho, &s1, &s2);

  shake256(trOfPk, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
  result = memcmp(trOfPk, tr, TRBYTES) == 0 ? 0 : -1;

  OPENSSL_cleanse(key, sizeof key);
  OPENSSL_cleanse(&s1, sizeof s1);
  OPENSSL_cleanse(&s2, sizeof s2);
  OPENSSL_cleanse(&t0, sizeof t0);
  return result;
}
