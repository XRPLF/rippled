# Sanitizer Configuration for Xrpld

This document explains how to properly configure and run sanitizers (`AddressSanitizer`,
`UndefinedBehaviorSanitizer`, `ThreadSanitizer`, `MemorySanitizer`) with the xrpld project.
Corresponding suppression files are located in the `sanitizers/suppressions` directory.

> [!CAUTION]
> Do not mix Address and Thread sanitizers - they are incompatible.
> Memory sanitizer cannot be mixed with either of them, and it needs Clang on Linux.
> Also, we don't yet support MSVC sanitizers, so this is only for Clang/GCC builds.

- [Sanitizer Configuration for Xrpld](#sanitizer-configuration-for-xrpld)
  - [Building with Sanitizers](#building-with-sanitizers)
    - [Summary](#summary)
    - [Build steps:](#build-steps)
      - [Install dependencies](#install-dependencies)
  - [Running Tests with Sanitizers](#running-tests-with-sanitizers)
    - [AddressSanitizer (ASAN)](#addresssanitizer-asan)
    - [ThreadSanitizer (TSan)](#threadsanitizer-tsan)
    - [LeakSanitizer (LSan)](#leaksanitizer-lsan)
    - [UndefinedBehaviorSanitizer (UBSan)](#undefinedbehaviorsanitizer-ubsan)
    - [MemorySanitizer (MSan)](#memorysanitizer-msan)
    - [Self-test of a sanitizer build](#self-test-of-a-sanitizer-build)
  - [Suppression Files](#suppression-files)
    - [`asan.supp`](#asansupp)
    - [`lsan.supp`](#lsansupp)
    - [`ubsan.supp`](#ubsansupp)
    - [`tsan.supp`](#tsansupp)
    - [`sanitizer-ignorelist.txt`](#sanitizer-ignorelisttxt)
  - [Troubleshooting](#troubleshooting)
    - ["ASAN is ignoring requested \_\_asan_handle_no_return" warnings](#asan-is-ignoring-requested-__asan_handle_no_return-warnings)
    - [Sanitizer Mismatch Errors](#sanitizer-mismatch-errors)
  - [References](#references)

## Building with Sanitizers

### Summary

Follow the same instructions as mentioned in [BUILD.md](../../BUILD.md) but with the following changes:

1. Make sure you have a clean build directory.
2. Set the `SANITIZERS` environment variable before calling `conan install`. Only set it once.
   Example: `export SANITIZERS=address,undefinedbehavior`
3. Use `--profile:all sanitizers` with Conan to build dependencies with sanitizer instrumentation.

   > [!NOTE]
   > Building with sanitizer-instrumented dependencies is slower but produces fewer false positives.

   > [!NOTE]
   > The profile adds `-O1` ahead of the build type's own flags, so a build type
   > that sets its own optimization level keeps it.

   > [!NOTE]
   > With GCC, a single sanitizer links its runtime statically (`-static-libasan` and friends),
   > so a system GCC needs the static runtime libraries installed.
   > Combining UBSan with ASan or TSan keeps the shared runtimes.

4. Set `ASAN_OPTIONS`, `LSAN_OPTIONS`, `UBSAN_OPTIONS` and `TSAN_OPTIONS` environment variables to configure sanitizer behavior when running executables. [More details below](#running-tests-with-sanitizers).

---

### Build steps:

```bash
cd /path/to/rippled
rm -rf .build
mkdir .build
cd .build
```

#### Install dependencies

The `SANITIZERS` environment variable is used during `conan install` command.

```bash
SANITIZERS=address,undefinedbehavior conan install .. --output-folder . --build missing --settings build_type=Debug --profile:all sanitizers
```

Proceed with the rest of the build instructions as mentioned in [BUILD.md](../../BUILD.md).

## Running Tests with Sanitizers

### Default options

A sanitizer build compiles the options of `sanitizers/suppressions/runtime-<sanitizer>-options.txt`
and the suppressions of `<sanitizer>.supp` into each executable. A binary thus runs with them when
no environment variable is set.

- An option in `ASAN_OPTIONS`, `LSAN_OPTIONS`, `TSAN_OPTIONS` or `UBSAN_OPTIONS` replaces the one
  that is compiled in. A `suppressions=<file>` there adds to the compiled-in suppressions.
- Only the UBSan runtime of Clang 23 and later reads compiled-in suppressions. With another
  compiler, a UBSan binary reads `ubsan.supp` from the source tree and stops when the file is not
  there. `suppressions=<file>` in `UBSAN_OPTIONS` then replaces that file.

The commands below set the same options through the environment, and show how to change one.

### AddressSanitizer (ASAN)

**IMPORTANT**: ASAN with Boost produces many false positives. Use these options:

```bash
export ASAN_OPTIONS="include=sanitizers/suppressions/runtime-asan-options.txt:suppressions=sanitizers/suppressions/asan.supp"
export LSAN_OPTIONS="include=sanitizers/suppressions/runtime-lsan-options.txt:suppressions=sanitizers/suppressions/lsan.supp"

# Run tests
./xrpld --unittest --unittest-jobs=5
```

**Why `detect_container_overflow=0`?**

- Boost intrusive containers (used in `AgedUnorderedContainer`) trigger false positives
- Boost context switching (used in `Workers.cpp`) confuses ASAN's stack tracking
- Since we usually don't build Boost (because we don't want to instrument Boost and detect issues in Boost code) with ASAN but use Boost containers in ASAN instrumented xrpld code, it generates false positives.
- Building dependencies with ASAN instrumentation reduces false positives. But we don't want to instrument dependencies like Boost with ASAN because it is slow (to compile as well as run tests) and not necessary.
- See: https://github.com/google/sanitizers/wiki/AddressSanitizerContainerOverflow
- More such flags are detailed [here](https://github.com/google/sanitizers/wiki/AddressSanitizerFlags)

### ThreadSanitizer (TSan)

```bash
export TSAN_OPTIONS="include=sanitizers/suppressions/runtime-tsan-options.txt:suppressions=sanitizers/suppressions/tsan.supp"

# Run tests
./xrpld --unittest --unittest-jobs=5
```

More details [here](https://github.com/google/sanitizers/wiki/ThreadSanitizerCppManual).

> [!IMPORTANT]
> TSan runs on the weekday schedule of the Trigger workflow, on a manual run of it and in the
> sanitizer chain of a tag, not on a pull request or in the merge queue. A finding cannot fail
> the job yet:
> `halt_on_error=false` continues past it, and the workflow adds `exitcode=0`
> to `TSAN_OPTIONS`. The job counts the findings into a warning annotation and
> uploads the test logs as the `tsan-logs-<config>` artifact. A crash under TSan
> does fail the job, since the workflow also sets `abort_on_error=1`. Once the
> findings are known and stable, drop `exitcode=0` so a new one fails the job,
> and suppress the rest.
>
> The other TSan configs run in the Weekly workflow and on a manual run of the Trigger workflow.

> [!IMPORTANT]
> Check lock order on Linux, where TSan reports
> `WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock)`. macOS
> arm64 reports no inversion, even for a double lock of a non-recursive mutex,
> though it does report races.

> [!TIP]
> The build defines `XRPL_ASAN`, `XRPL_TSAN`, `XRPL_UBSAN` or `XRPL_MSAN` per
> active sanitizer (`address`, `thread`, `undefinedbehavior` or `memory`). Test them with
> `#ifdef` inside a test body to skip a check that only applies under one
> sanitizer, so every build still compiles the test.

### LeakSanitizer (LSan)

LSan is automatically enabled with ASAN. To disable it:

```bash
export ASAN_OPTIONS="detect_leaks=0"
```

More details [here](https://github.com/google/sanitizers/wiki/AddressSanitizerLeakSanitizer).

### UndefinedBehaviorSanitizer (UBSan)

```bash
export UBSAN_OPTIONS="include=sanitizers/suppressions/runtime-ubsan-options.txt:suppressions=sanitizers/suppressions/ubsan.supp"

# Run tests
./xrpld --unittest --unittest-jobs=5
```

More details [here](https://clang.llvm.org/docs/undefinedbehaviorSanitizer.html).

### MemorySanitizer (MSan)

MSan reports a read of uninitialized memory. It treats memory that uninstrumented code wrote as
uninitialized, so every library of the program must be instrumented. The `sanitizers` profile instruments the Conan dependencies and
builds OpenSSL without its assembly. For the C++ standard library, it needs `MSAN_LIBCXX_DIR`: the
install prefix of a libc++ that is built with MSan.

On Linux, the Nix dev shell `clang-msan` has such a libc++ and sets `MSAN_LIBCXX_DIR` to it (see
[nix.md](./nix.md#choosing-a-different-compiler)). Install the dependencies in that shell:

```bash
nix develop .#clang-msan
SANITIZERS=memory conan install .. --output-folder . \
    --build missing --settings build_type=Debug --profile:all sanitizers
```

Without Nix, build the `runtimes` directory of the LLVM release of your Clang with
`LLVM_ENABLE_RUNTIMES="libcxx;libcxxabi;libunwind"`, `LLVM_USE_SANITIZER=MemoryWithOrigins` and
`LIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON`, because xrpld links the C++ library statically.

MSan has no runtime suppressions file, and stops at the first report. To skip instrumenting a file,
add it under a `[memory]` section of [`sanitizer-ignorelist.txt`](#sanitizer-ignorelisttxt).

```bash
# Run tests
./xrpld --unittest --unittest-jobs=5
```

More details [here](https://clang.llvm.org/docs/MemorySanitizer.html).

> [!NOTE]
> The `hello_world` Rust crate is not instrumented, so the C++ test that reads the string it returns
> is likely to report under MSan. Build the crate with MSan, or pass `-Drust=OFF`.

### Self-test of a sanitizer build

The `xrpld` binary of a sanitizer build has the hidden option `--sanitizer`. With it, `xrpld`
causes one finding for each sanitizer of the build, in this order, and then exits:

| Sanitizer                  | Finding                                            | Function                         | Suppression               |
| -------------------------- | -------------------------------------------------- | -------------------------------- | ------------------------- |
| ThreadSanitizer            | a data race                                        | `sanitizerSelfTestRace`          | `race`                    |
| AddressSanitizer           | a memory leak, which LeakSanitizer reports at exit | `sanitizerSelfTestLeak`          | `leak`, in `LSAN_OPTIONS` |
| MemorySanitizer            | a read of an uninitialized value                   | `sanitizerSelfTestUninitialized` | none                      |
| UndefinedBehaviorSanitizer | a signed integer overflow                          | `sanitizerSelfTestOverflow`      | `signed-integer-overflow` |

MemorySanitizer and UndefinedBehaviorSanitizer stop the process at a finding, so a build
with both shows only the first of the two.

Use it to see if a report names functions and source files, and if a suppression matches them:

```bash
./xrpld --sanitizer
echo "race:sanitizerSelfTestRace" >/tmp/test.supp
TSAN_OPTIONS=suppressions=/tmp/test.supp ./xrpld --sanitizer
```

- UndefinedBehaviorSanitizer prints the stack of a finding only with
  `UBSAN_OPTIONS=print_stacktrace=1`.
- UndefinedBehaviorSanitizer stops the process at its finding, and LeakSanitizer then reports
  nothing. A build with `address,undefinedbehavior` shows the leak only with
  `UBSAN_OPTIONS=halt_on_error=false`.

A sanitizer names a function or a file, and applies a suppression that names one, only with the
debug info of the binary and a symbolizer on `PATH`. Without them, a frame of a report reads
`<null> <null> (xrpld+0x820bb0d)`.

- Every sanitizer uses `llvm-symbolizer`, but not under a versioned name such as
  `llvm-symbolizer-19`.
- `addr2line` is the alternative. ThreadSanitizer uses it by default, AddressSanitizer and
  LeakSanitizer only with `allow_addr2line=1` in `ASAN_OPTIONS`. The `addr2line` of binutils 2.38
  and older cannot read the line tables that clang writes.

## Suppression Files

[!NOTE] Attached files contain more details.

### [`asan.supp`](../../sanitizers/suppressions/asan.supp)

- **Purpose**: Suppress AddressSanitizer (ASAN) errors only
- **Format**: `interceptor_name:<pattern>` where pattern matches file names. Supported suppression types are:
  - interceptor_name
  - interceptor_via_fun
  - interceptor_via_lib
  - odr_violation
- **More info**: [AddressSanitizer](https://github.com/google/sanitizers/wiki/AddressSanitizer)
- **Note**: Cannot suppress stack-buffer-overflow, container-overflow, etc.

### [`lsan.supp`](../../sanitizers/suppressions/lsan.supp)

- **Purpose**: Suppress LeakSanitizer (LSan) errors only
- **Format**: `leak:<pattern>` where pattern matches function/file names
- **More info**: [LeakSanitizer](https://github.com/google/sanitizers/wiki/AddressSanitizerLeakSanitizer)

### [`ubsan.supp`](../../sanitizers/suppressions/ubsan.supp)

- **Purpose**: Suppress undefinedbehaviorSanitizer errors
- **Format**: `<error_type>:<pattern>` (e.g., `unsigned-integer-overflow:protobuf`)
- **Covers**: Intentional overflows in third-party libraries (protobuf, gRPC, abseil, stdlib, and C libraries such as OpenSSL, secp256k1, ed25519, c-ares, xxHash, lz4, sqlite3)
- More info [UBSan suppressions](https://clang.llvm.org/docs/SanitizerSpecialCaseList.html).

### [`tsan.supp`](../../sanitizers/suppressions/tsan.supp)

- **Purpose**: Suppress ThreadSanitizer warnings
- **Format**: `<type>:<pattern>` where pattern matches function/file names, and
  type is `race`, `deadlock`, `signal`, `mutex` or `called_from_lib`
- **More info**: [ThreadSanitizer suppressions](https://github.com/google/sanitizers/wiki/ThreadSanitizerSuppressions)

### [`sanitizer-ignorelist.txt`](../../sanitizers/suppressions/sanitizer-ignorelist.txt)

- **Purpose**: Compile-time ignorelist for all sanitizers
- **Usage**: Passed via `-fsanitize-ignorelist=absolute/path/to/sanitizer-ignorelist.txt`
- **Format**: `<entity>:<glob>` (e.g. `src:*Workers.cpp`)
- **Note**: An entry above the first section applies to every sanitizer. An
  entry below a section header, such as `[address]` or `[memory]`, applies to
  that sanitizer only.
- **Note**: Not a suppressions file. Clang looks up only the entities `src`,
  `fun`, `global`, `type` and `mainfile`, so a `race:` or `deadlock:` entry
  parses but does nothing. Those belong in `tsan.supp`.
- **Note**: The glob must match the whole absolute path the compiler receives.
  `src:core/detail/Workers.cpp` matches nothing; `src:*core/detail/Workers.cpp`
  does.
- **Note**: To confirm an entry works, compile the file with and without it and
  compare the calls the sanitizer planted, e.g.
  `nm -u <file>.o | grep -cE '__tsan_(read|write)'`. Ignore `__tsan_func_entry`
  and `__tsan_init`, which an ignored file still has.

## Troubleshooting

### "ASAN is ignoring requested \_\_asan_handle_no_return" warnings

These warnings appear when using Boost context switching and are harmless. They indicate potential false positives.

### Sanitizer Mismatch Errors

If you see undefined symbols like `___tsan_atomic_load` when building with ASAN:

**Problem**: Dependencies were built with a different sanitizer than the main project.

**Solution**: Rebuild everything with the same sanitizer:

```bash
rm -rf .build
# Then follow the build instructions above
```

Then review the log files: `asan.log.*`, `ubsan.log.*`, `tsan.log.*`

## References

- [AddressSanitizer Wiki](https://github.com/google/sanitizers/wiki/AddressSanitizer)
- [AddressSanitizer Flags](https://github.com/google/sanitizers/wiki/AddressSanitizerFlags)
- [Container Overflow Detection](https://github.com/google/sanitizers/wiki/AddressSanitizerContainerOverflow)
- [UndefinedBehavior Sanitizer](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html)
- [ThreadSanitizer](https://github.com/google/sanitizers/wiki/ThreadSanitizerCppManual)
