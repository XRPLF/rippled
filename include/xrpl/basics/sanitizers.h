#pragma once

// Helper to disable ASan/HwASan for specific functions
/*
 ASAN flags some false positives with sudden jumps in control flow, like
 exceptions, or when encountering coroutine stack switches. This macro can be used to disable ASAN
 instrumentation for specific functions.
*/
#if defined(__GNUC__) || defined(__clang__)
#define XRPL_NO_SANITIZE_ADDRESS __attribute__((no_sanitize("address", "hwaddress")))
#else
#define XRPL_NO_SANITIZE_ADDRESS
#endif

// Helper to disable the unsigned integer overflow check for specific functions
/*
 Clang's unsigned-integer-overflow check reports unsigned arithmetic that wraps, which is defined
 behavior. This macro can be used to disable the check for a function whose arithmetic wraps by
 design, such as the compression function of a hash. GCC has no such check.
*/
#if defined(__clang__)
#define XRPL_NO_SANITIZE_UNSIGNED_OVERFLOW __attribute__((no_sanitize("unsigned-integer-overflow")))
#else
#define XRPL_NO_SANITIZE_UNSIGNED_OVERFLOW
#endif
