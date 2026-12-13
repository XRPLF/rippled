#include <fips202.h>

#include <openssl/evp.h>

#include <stdio.h>
#include <stdlib.h>

/*
 * An OpenSSL failure here is an allocation failure or a broken library, which
 * the Falcon code has no way to report: it aborts, as PQClean's own fips202.c
 * does when an allocation fails.
 */
static void shakeFail(char const *what)
{
  fprintf(stderr, "Falcon SHAKE256: %s failed\n", what);
  abort();
}

void shake256_inc_init(shake256incctx *state)
{
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (ctx == NULL)
    shakeFail("EVP_MD_CTX_new");
  if (EVP_DigestInit_ex(ctx, EVP_shake256(), NULL) != 1)
    shakeFail("EVP_DigestInit_ex");
  state->ctx = ctx;
}

void shake256_inc_absorb(shake256incctx *state, uint8_t const *input,
                         size_t inlen)
{
  if (EVP_DigestUpdate((EVP_MD_CTX *)state->ctx, input, inlen) != 1)
    shakeFail("EVP_DigestUpdate");
}

void shake256_inc_finalize(shake256incctx *state)
{
  /* EVP_DigestSqueeze pads and switches to squeezing on its first call. */
  (void)state;
}

void shake256_inc_squeeze(uint8_t *output, size_t outlen, shake256incctx *state)
{
  if (outlen == 0)
    return;
  if (EVP_DigestSqueeze((EVP_MD_CTX *)state->ctx, output, outlen) != 1)
    shakeFail("EVP_DigestSqueeze");
}

void shake256_inc_ctx_release(shake256incctx *state)
{
  EVP_MD_CTX_free((EVP_MD_CTX *)state->ctx);
  state->ctx = NULL;
}
