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

The `xrpld` binary, the test binaries and the benchmarks of a sanitizer build have the
default options of each active sanitizer compiled in. The options are the lines of
`sanitizers/suppressions/runtime-<sanitizer>-options.txt` at the time the build is
configured, plus the path of the suppression file `<sanitizer>.supp`. A binary thus runs
with them when no environment variable is set.

- The directory of the suppression files is fixed when the build is configured. The
  default is `sanitizers/suppressions` of the source tree. Set
  `-Dsanitizer_suppressions_dir=<directory>` for a binary that runs somewhere else, as the
  packaged builds do. The directory can contain a space, but not a single quote or a
  semicolon.
- A sanitizer stops the process at startup, with `failed to read suppressions file`, when
  the file is not there.
- An option in `ASAN_OPTIONS`, `LSAN_OPTIONS`, `TSAN_OPTIONS` or `UBSAN_OPTIONS` replaces
  the one that is compiled in, and `suppressions=<file>` there replaces the file.

The commands below set the same options through the environment. They are necessary for a
binary that runs where the configured directory does not exist, and they show how to
change an option.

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
> The `debian-clang-release-amd64-tsan` CI config lists only the `schedule`,
> `tag_sanitizers` and `workflow_dispatch` events, so TSan runs on the Trigger
> workflow's weekday schedule, on a manual run of it and in the sanitizer chain
> of a tag, not on a pull request or in the merge queue. A finding cannot fail
> the job yet:
> `halt_on_error=false` continues past it, and the workflow adds `exitcode=0`
> to `TSAN_OPTIONS`. The job counts the findings into a warning annotation and
> uploads the test logs as the `tsan-logs-<config>` artifact. A crash under TSan
> does fail the job, since the workflow also sets `abort_on_error=1`. Once the
> findings are known and stable, drop `exitcode=0` so a new one fails the job,
> and suppress the rest.
>
> The `ubuntu-gcc-debug-amd64-tsan`, `ubuntu-gcc-release-amd64-tsan` and
> `ubuntu-clang-debug-amd64-tsan` configs list the `weekly` and
> `workflow_dispatch` events, so they run in the Weekly workflow on Sunday and
> on a manual run of the Trigger workflow.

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

MSan reports a read of uninitialized memory. It works only with Clang on Linux. The profile rejects
GCC, Apple Clang and other systems. It cannot be combined with `address` or `thread`. It can be
combined with `undefinedbehavior`.

MSan needs every library the program uses to be instrumented. A read of memory that uninstrumented
code wrote is reported as uninitialized. That includes the C++ standard library. The Linux toolchain
links Clang against GCC's libstdc++, which is not instrumented. So a trustworthy MSan build needs a
libc++ built with MSan.

The `sanitizers` profile handles the rest:

- It instruments every Conan dependency, as for the other sanitizers.
- It builds OpenSSL with `no-asm`. OpenSSL's assembly writes memory that MSan cannot see.
- When `MSAN_LIBCXX_DIR` is set, it sets `compiler.libcxx=libc++` and points the C++ include and
  library paths at that libc++. When it is unset, the build keeps libstdc++, and reports from
  library code can be false.
- It adds `-fsanitize-memory-track-origins=2`, so a report says where the uninitialized value came
  from.

Build libc++ with MSan once, from the LLVM release of the Clang that builds xrpld. xrpld links the
C++ library statically, so the static libc++ has to carry libc++abi as well:

```bash
CLANG_VERSION="$(clang -dumpversion)"
git clone --depth=1 --branch "llvmorg-${CLANG_VERSION}" https://github.com/llvm/llvm-project.git
cmake -G Ninja -S llvm-project/runtimes -B libcxx-msan \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DLLVM_ENABLE_RUNTIMES="libcxx;libcxxabi;libunwind" \
    -DLLVM_USE_SANITIZER=MemoryWithOrigins \
    -DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON \
    -DCMAKE_INSTALL_PREFIX="${HOME}/libcxx-msan"
cmake --build libcxx-msan --target install
```

Then install the dependencies with it:

```bash
MSAN_LIBCXX_DIR="${HOME}/libcxx-msan" SANITIZERS=memory conan install .. --output-folder . \
    --build missing --settings build_type=Debug --profile:all sanitizers
```

The profile fails if `MSAN_LIBCXX_DIR` is set but is not an absolute path, contains
whitespace, or has no `include/c++/v1` or no `lib` directory.

MSan has no runtime suppressions file, and `MSAN_OPTIONS` needs no setting. By default, MSan stops
at the first report and exits with an error. To skip instrumenting a file, add it under a `[memory]`
section of [`sanitizer-ignorelist.txt`](#sanitizer-ignorelisttxt).

```bash
# Run tests
./xrpld --unittest --unittest-jobs=5
```

More details [here](https://clang.llvm.org/docs/MemorySanitizer.html).

> [!IMPORTANT]
> The `ubuntu-clang-debug-amd64-msan` and `ubuntu-clang-release-amd64-msan` CI configs build where
> the `debian-clang-release-amd64-asan` package builds, except on a tag, which builds only packaged
> configs. They build against libstdc++ for now, because the nix CI images ship no MSan-instrumented
> libc++. So a report from them can be false. To make them trustworthy:
>
> - Provide such a libc++ in the images.
> - Set `MSAN_LIBCXX_DIR` in both jobs that install the dependencies:
>   `reusable-build-test-config.yml` and `upload-conan-deps.yml`.
> - Deal with the Rust crate, as the note below says.

> [!NOTE]
> The `hello_world` Rust crate is not instrumented. The C++ test that reads the string it returns is
> likely to report under MSan. Build the crate with MSan, or pass `-Drust=OFF` to the MSan configs.

### Self-test of a sanitizer build

The `xrpld` binary of a sanitizer build has the option `--sanitizer`. A build without a
sanitizer does not have it, and `xrpld --help` does not show it. With the option, `xrpld`
causes one finding for each sanitizer of the build, in this order, and then exits:

| Sanitizer                  | Finding                                            | Function                         |
| -------------------------- | -------------------------------------------------- | -------------------------------- |
| ThreadSanitizer            | a data race                                        | `sanitizerSelfTestRace`          |
| AddressSanitizer           | a memory leak, which LeakSanitizer reports at exit | `sanitizerSelfTestLeak`          |
| MemorySanitizer            | a read of an uninitialized value                   | `sanitizerSelfTestUninitialized` |
| UndefinedBehaviorSanitizer | a signed integer overflow                          | `sanitizerSelfTestOverflow`      |

MemorySanitizer and UndefinedBehaviorSanitizer stop the process at a finding, so a build
with both shows only the first of the two.

The functions are in `src/xrpld/app/main/SanitizerSelfTest.cpp`. Use the option to see if
a report names functions and source files, and if a suppression matches them:

```bash
./xrpld --sanitizer
echo "race:sanitizerSelfTestRace" >/tmp/test.supp
TSAN_OPTIONS=suppressions=/tmp/test.supp ./xrpld --sanitizer
```

- The report must have a frame with the function, the file and a line, such as
  `#0 xrpl::(anonymous namespace)::sanitizerSelfTestRace() /.../src/xrpld/app/main/SanitizerSelfTest.cpp:<line>`.
- UndefinedBehaviorSanitizer prints the stack of a finding only with
  `UBSAN_OPTIONS=print_stacktrace=1`. The type of its suppression is
  `signed-integer-overflow`, that of LeakSanitizer is `leak`, in `LSAN_OPTIONS`.
- The overflow comes last, because the default options of UndefinedBehaviorSanitizer stop
  the process at a finding. LeakSanitizer does not report at such a stop. A build with
  `address,undefinedbehavior` thus shows the leak only with
  `UBSAN_OPTIONS=halt_on_error=false`.
- The install test of the sanitizer packages uses the option, see
  [`package/README.md`](../../package/README.md). Do not add a suppression or an
  ignorelist entry that matches these functions or this file.

## Suppression Files

[!NOTE] Attached files contain more details.

A pattern that matches a function or a file name applies only when the sanitizer can name
them. For that, the sanitizer needs the debug info of the binary and a symbolizer program
on `PATH`. Without them, a frame of a report reads `<null> <null> (xrpld+0x820bb0d)` and
the pattern matches nothing.

- `llvm-symbolizer` is the symbolizer that every sanitizer uses when it finds it. A
  versioned name, such as `llvm-symbolizer-19`, is not found.
- `addr2line` is the alternative. ThreadSanitizer uses it by default, AddressSanitizer and
  LeakSanitizer only with `allow_addr2line=1` in `ASAN_OPTIONS`. The `addr2line` of
  binutils 2.38 and older cannot read the line tables that clang writes, so a pattern
  with a file name does not match there.
- A sanitizer package installs both parts: its debug symbols, in its `-dbgsym` package,
  and the `llvm` package for `llvm-symbolizer`.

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
