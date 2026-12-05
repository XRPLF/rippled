#pragma once

#ifndef XRPL_FALCON_SHIMS_FIPS202_H
#define XRPL_FALCON_SHIMS_FIPS202_H

/*
 * The incremental SHAKE256 API that PQClean's Falcon code calls (inner.h maps
 * inner_shake256_* onto these names), implemented on OpenSSL's EVP SHAKE256
 * in fips202.c. A context is one EVP_MD_CTX: absorb before finalize, squeeze
 * any number of times after it.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    void* ctx;
} shake256incctx;

void
shake256_inc_init(shake256incctx* state);

void
shake256_inc_absorb(shake256incctx* state, uint8_t const* input, size_t inlen);

void
shake256_inc_finalize(shake256incctx* state);

void
shake256_inc_squeeze(uint8_t* output, size_t outlen, shake256incctx* state);

void
shake256_inc_ctx_release(shake256incctx* state);

#ifdef __cplusplus
}
#endif

#endif
