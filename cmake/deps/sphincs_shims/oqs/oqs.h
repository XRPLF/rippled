#pragma once

#ifndef XRPL_SPHINCS_SHIMS_OQS_H
#define XRPL_SPHINCS_SHIMS_OQS_H

/*
 * slhdsa-c includes <oqs/oqs.h> for one name, OQS_API, which marks a symbol
 * for export from the liboqs shared library. xrpld links the code into
 * libxrpl, so the mark is empty. liboqs's own oqs.h and its generated
 * oqsconfig.h are not used.
 */
#define OQS_API

#endif
