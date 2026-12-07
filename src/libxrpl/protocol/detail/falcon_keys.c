#include <xrpl/protocol/detail/falcon.h>

#include <inner.h>

#include <openssl/crypto.h>

/* Falcon-512: n = 2^9. */
enum { kLogN = 9, kN = 512 };

/* Size of the seed crypto_sign_keypair draws from randombytes. */
enum { kKeygenSeedBytes = 48 };

/* Encodes f, g, F into sk and h into pk, as crypto_sign_keypair does. */
static int encodeKeys(uint8_t *pk, uint8_t *sk, int8_t const *f,
                      int8_t const *g, int8_t const *F, uint16_t const *h)
{
  size_t u = 1;
  size_t v = 0;

  sk[0] = 0x50 + kLogN;
  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_encode(
      sk + u, XRPL_FALCON_SECRET_KEY_BYTES - u, f, kLogN,
      PQCLEAN_FALCONPADDED512_CLEAN_max_fg_bits[kLogN]);
  if (v == 0)
    return -1;
  u += v;
  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_encode(
      sk + u, XRPL_FALCON_SECRET_KEY_BYTES - u, g, kLogN,
      PQCLEAN_FALCONPADDED512_CLEAN_max_fg_bits[kLogN]);
  if (v == 0)
    return -1;
  u += v;
  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_encode(
      sk + u, XRPL_FALCON_SECRET_KEY_BYTES - u, F, kLogN,
      PQCLEAN_FALCONPADDED512_CLEAN_max_FG_bits[kLogN]);
  if (v == 0)
    return -1;
  u += v;
  if (u != XRPL_FALCON_SECRET_KEY_BYTES)
    return -1;

  pk[0] = 0x00 + kLogN;
  v = PQCLEAN_FALCONPADDED512_CLEAN_modq_encode(
      pk + 1, XRPL_FALCON_PUBLIC_KEY_BYTES - 1, h, kLogN);
  if (v != XRPL_FALCON_PUBLIC_KEY_BYTES - 1)
    return -1;
  return 0;
}

int xrpl_falcon_keypair_from_seed(uint8_t *pk, uint8_t *sk, uint8_t const *seed,
                                  size_t seedLen)
{
  union
  {
    uint8_t b[FALCON_KEYGEN_TEMP_9];
    uint64_t dummyU64;
    fpr dummyFpr;
  } tmp;
  int8_t f[kN];
  int8_t g[kN];
  int8_t F[kN];
  uint16_t h[kN];
  uint8_t keygenSeed[kKeygenSeedBytes];
  inner_shake256_context rng;
  int result = 0;

  /* The 48-byte keygen seed: the first bytes of SHAKE256 of the seed. */
  inner_shake256_init(&rng);
  inner_shake256_inject(&rng, seed, seedLen);
  inner_shake256_flip(&rng);
  inner_shake256_extract(&rng, keygenSeed, sizeof keygenSeed);
  inner_shake256_ctx_release(&rng);

  /* The steps of crypto_sign_keypair, with keygenSeed in place of its
   * randombytes call. */
  inner_shake256_init(&rng);
  inner_shake256_inject(&rng, keygenSeed, sizeof keygenSeed);
  inner_shake256_flip(&rng);
  PQCLEAN_FALCONPADDED512_CLEAN_keygen(&rng, f, g, F, NULL, h, kLogN, tmp.b);
  inner_shake256_ctx_release(&rng);

  result = encodeKeys(pk, sk, f, g, F, h);

  OPENSSL_cleanse(keygenSeed, sizeof keygenSeed);
  OPENSSL_cleanse(&tmp, sizeof tmp);
  OPENSSL_cleanse(f, sizeof f);
  OPENSSL_cleanse(g, sizeof g);
  OPENSSL_cleanse(F, sizeof F);
  return result;
}

int xrpl_falcon_public_from_secret(uint8_t *pk, uint8_t const *sk)
{
  union
  {
    uint8_t b[4 * kN];
    uint64_t dummyU64;
    fpr dummyFpr;
  } tmp;
  int8_t f[kN];
  int8_t g[kN];
  int8_t F[kN];
  int8_t G[kN];
  uint16_t h[kN];
  size_t u = 1;
  size_t v = 0;
  int result = -1;

  if (sk[0] != 0x50 + kLogN)
    return -1;

  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_decode(
      f, kLogN, PQCLEAN_FALCONPADDED512_CLEAN_max_fg_bits[kLogN], sk + u,
      XRPL_FALCON_SECRET_KEY_BYTES - u);
  if (v == 0)
    goto done;
  u += v;
  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_decode(
      g, kLogN, PQCLEAN_FALCONPADDED512_CLEAN_max_fg_bits[kLogN], sk + u,
      XRPL_FALCON_SECRET_KEY_BYTES - u);
  if (v == 0)
    goto done;
  u += v;
  v = PQCLEAN_FALCONPADDED512_CLEAN_trim_i8_decode(
      F, kLogN, PQCLEAN_FALCONPADDED512_CLEAN_max_FG_bits[kLogN], sk + u,
      XRPL_FALCON_SECRET_KEY_BYTES - u);
  if (v == 0)
    goto done;
  u += v;
  if (u != XRPL_FALCON_SECRET_KEY_BYTES)
    goto done;

  if (!PQCLEAN_FALCONPADDED512_CLEAN_complete_private(G, f, g, F, kLogN, tmp.b))
    goto done;
  if (!PQCLEAN_FALCONPADDED512_CLEAN_compute_public(h, f, g, kLogN, tmp.b))
    goto done;

  pk[0] = 0x00 + kLogN;
  if (PQCLEAN_FALCONPADDED512_CLEAN_modq_encode(
          pk + 1, XRPL_FALCON_PUBLIC_KEY_BYTES - 1, h, kLogN) !=
      XRPL_FALCON_PUBLIC_KEY_BYTES - 1)
    goto done;
  result = 0;

done:
  OPENSSL_cleanse(&tmp, sizeof tmp);
  OPENSSL_cleanse(f, sizeof f);
  OPENSSL_cleanse(g, sizeof g);
  OPENSSL_cleanse(F, sizeof F);
  OPENSSL_cleanse(G, sizeof G);
  return result;
}
