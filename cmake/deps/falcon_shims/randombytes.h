#pragma once

#ifndef XRPL_FALCON_SHIMS_RANDOMBYTES_H
#define XRPL_FALCON_SHIMS_RANDOMBYTES_H

/*
 * PQClean's Falcon code draws its key generation seed and its signing nonce
 * and sampler seed from randombytes. xrpld defines xrpl_falcon_randombytes in
 * src/libxrpl/protocol/SecretKey.cpp on xrpl::cryptoPrng().
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void
xrpl_falcon_randombytes(uint8_t* output, size_t n);

#ifdef __cplusplus
}
#endif

#define randombytes xrpl_falcon_randombytes

#endif
