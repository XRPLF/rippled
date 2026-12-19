<!-- cspell:words mainfile -->

# Sanitizer Configuration for Xrpld

This document explains how to properly configure and run sanitizers (`AddressSanitizer`,
`UndefinedBehaviorSanitizer`, `ThreadSanitizer`, `MemorySanitizer`) with the xrpld project.
Corresponding suppression files are located in the `sanitizers/suppressions` directory.

> [!CAUTION]
> Do not mix Address and Thread sanitizers - they are incompatible.
> Memory sanitizer cannot be mixed with either of them, and it needs Clang on Linux.
> Also, we don't yet support MSVC sanitizers, so this is only for Clang/GCC builds.
> Sanitizer builds use the system allocator, so they cannot enable the
> [`jemalloc`](../../BUILD.md#jemalloc) option.

- [Sanitizer Configuration for Xrpld](#sanitizer-configuration-for-xrpld)
  - [Building with Sanitizers](#building-with-sanitizers)
    - [Summary](#summary)
    - [Build steps:](#build-steps)
      - [Install dependencies](#install-dependencies)
  - [Running Tests with Sanitizers](#running-tests-with-sanitizers)
    - [What a finding does](#what-a-finding-does)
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
   > With Clang, UBSan builds also get the `unsigned-integer-overflow` check, which reports defined behavior.
   > Only xrpld is compiled with it. The Conan packages are compiled without it.

   > [!NOTE]
   > With GCC, a single sanitizer links its runtime statically (`-static-libasan` and friends),
   > so a system GCC needs the static runtime libraries installed.
   > Combining UBSan with ASan or TSan keeps the shared runtimes.

4. Optionally, set `ASAN_OPTIONS`, `LSAN_OPTIONS`, `MSAN_OPTIONS`, `UBSAN_OPTIONS` and `TSAN_OPTIONS` environment variables to configure sanitizer behavior when running executables. [More details below](#running-tests-with-sanitizers).

   > [!NOTE]
   > Every executable has the `runtime-*-options.txt` options and the `*.supp` suppressions of its sanitizers compiled in,
   > through the runtime's `__*_default_options()` and `__*_default_suppressions()` hooks,
   > so it runs with them without these variables. A variable overrides a compiled-in option.

   > [!WARNING]
   > Stock GCC before 17 and Apple Clang 21 do not call `__ubsan_default_suppressions()`, so their UBSan builds lose the compiled-in suppressions
   > while still halting on a report. The Nix `.#gcc` toolchain is patched to call it (see [nix.md](./nix.md#choosing-a-different-compiler));
   > with any other GCC or with Apple Clang, set `UBSAN_OPTIONS=suppressions=sanitizers/suppressions/ubsan.supp`.

---

### Build steps:

```bash
cd /path/to/xrpld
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

### What a finding does

The options that are compiled into a binary decide what a finding that is not suppressed does:

| Sanitizer                  | Compiled-in option   | The process          |
| -------------------------- | -------------------- | -------------------- |
| AddressSanitizer           | `halt_on_error=true` | stops with status 1  |
| UndefinedBehaviorSanitizer | `halt_on_error=true` | stops with status 1  |
| MemorySanitizer            | `halt_on_error=true` | stops with status 1  |
| ThreadSanitizer            | `halt_on_error=true` | stops with status 66 |

In a Clang build that also has ThreadSanitizer, an UndefinedBehaviorSanitizer finding gives status 66.

LeakSanitizer reports a leak when the process exits, and the AddressSanitizer option then makes
the exit status 1.

To continue after a finding, set `halt_on_error=false` in `ASAN_OPTIONS`, `MSAN_OPTIONS`,
`UBSAN_OPTIONS` or `TSAN_OPTIONS`.
AddressSanitizer and MemorySanitizer can continue because the builds have
`-fsanitize-recover=address` and `-fsanitize-recover=memory`.
A process that continues exits with status 0 if nothing else fails, so read its output.
A ThreadSanitizer process that continues exits with status 66 at its end, and a MemorySanitizer
process with status 1.
After a first AddressSanitizer finding, memory can be damaged, so a later report or failure of the
same process can be a consequence of the first one.

CI continues. The test steps of `reusable-build-test-config.yml` set
`halt_on_error=0:exitcode=0:abort_on_error=1` in the four variables. A test program then continues
after a finding and exits with status 0, so that the later test steps run and one run shows the
findings of all of them. A crash still fails its test step. A test step stops before report 101, so
that a finding in common code does not give a very long run. After the tests,
`.github/scripts/report-sanitizer-findings.sh` counts the reports in the test logs by kind, and
fails the job if there is one. The job uploads the test logs as the `sanitizer-logs-<config>`
artifact, which has the complete reports.

### AddressSanitizer (ASAN)

**IMPORTANT**: ASAN with Boost produces many false positives,
so `runtime-asan-options.txt` turns some checks off.
The binary has those options compiled in.

**Why `detect_container_overflow=0`?**

- Boost intrusive containers (used in `AgedUnorderedContainer`) trigger false positives
- Boost context switching (used in `Workers.cpp`) confuses ASAN's stack tracking
- Since we usually don't build Boost (because we don't want to instrument Boost and detect issues in Boost code) with ASAN but use Boost containers in ASAN instrumented xrpld code, it generates false positives.
- Building dependencies with ASAN instrumentation reduces false positives. But we don't want to instrument dependencies like Boost with ASAN because it is slow (to compile as well as run tests) and not necessary.
- See: https://github.com/google/sanitizers/wiki/AddressSanitizerContainerOverflow
- More such flags are detailed [here](https://github.com/google/sanitizers/wiki/AddressSanitizerFlags)

### ThreadSanitizer (TSan)

More details [here](https://github.com/google/sanitizers/wiki/ThreadSanitizerCppManual).

> [!IMPORTANT]
> The `debian-clang-release-amd64-tsan` CI config lists only the `schedule`,
> `tag_sanitizers` and `workflow_dispatch` events, so TSan runs on the Trigger
> workflow's weekday schedule, on a manual run of it and in the sanitizer chain
> of a tag, not on a pull request or in the merge queue. A finding that is not
> suppressed fails the job, see [above](#what-a-finding-does).
>
> The other TSan configs run in the Weekly workflow and on a manual run of the
> Trigger workflow.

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

More details [here](https://clang.llvm.org/docs/undefinedbehaviorSanitizer.html).

### MemorySanitizer (MSan)

MSan reports a read of uninitialized memory. It treats memory that uninstrumented code wrote as
uninitialized, so every library of the program must be instrumented. The `sanitizers` profile
instruments the Conan dependencies. The build compiles OpenSSL and ed25519 without their
assembly, because MSan cannot see the memory that this assembly writes. It compiles
Boost.Filesystem without `statx`, because MSan does not intercept that call.

> [!IMPORTANT]
> The tests take approximately three hours with MSan. Thus the
> `debian-clang-release-amd64-msan` CI config lists only the `schedule`,
> `tag_sanitizers` and `workflow_dispatch` events, as the TSan config does, and the
> `ubuntu-clang-debug-amd64-msan` config runs in the Weekly workflow and on a
> manual run of the Trigger workflow. MSan does not run on a pull request or in
> the merge queue.

For the C++ standard library, the profile compiles with `msan-clang` and `msan-clang++`. These are
`clang` and `clang++` with a libc++ that is built with MSan. The Nix dev shell `clang-msan` and the
CI images have them (see [nix.md](./nix.md#choosing-a-different-compiler)). Install the
dependencies in that shell:

```bash
nix develop .#clang-msan
SANITIZERS=memory conan install .. --output-folder . \
    --build missing --settings build_type=Debug --profile:all sanitizers
```

MSan has no runtime suppressions file. To skip instrumenting a file,
add it under a `[memory]` section of [`sanitizer-ignorelist.txt`](#sanitizer-ignorelisttxt).

The embedded tests use a lot of memory under MSan, because each test process records the origin of
every uninitialized value. Use few jobs. CI uses 4.

For the same reason, the compiled-in options keep 5 frames of the stack of each heap allocation
(`malloc_context_size=5`), where the MSan default is 20. Only the "created by a heap allocation"
part of a report is shorter. To get the full stack of that part, run the test again with
`MSAN_OPTIONS=malloc_context_size=20`. No new build is necessary.

```bash
# Run tests
./xrpld --unittest --unittest-jobs=4
```

More details [here](https://clang.llvm.org/docs/MemorySanitizer.html).

> [!NOTE]
> The `hello_world` Rust crate is not instrumented, so the C++ test that reads the string it
> returns gives a report under MSan. Pass `-Drust=OFF`, as the MSan configs of CI do, until the
> crates are built with MSan.

### Self-test of a sanitizer build

The `xrpld` binary of a sanitizer build has the hidden option `--sanitizer`. With it, `xrpld`
causes one finding for each sanitizer of the build, in this order, and then exits:

| Sanitizer                  | Finding                                            | Function                         | Suppression               |
| -------------------------- | -------------------------------------------------- | -------------------------------- | ------------------------- |
| ThreadSanitizer            | a data race                                        | `sanitizerSelfTestRace`          | `race`                    |
| AddressSanitizer           | a memory leak, which LeakSanitizer reports at exit | `sanitizerSelfTestLeak`          | `leak`, in `LSAN_OPTIONS` |
| MemorySanitizer            | a read of an uninitialized value                   | `sanitizerSelfTestUninitialized` | none                      |
| UndefinedBehaviorSanitizer | a signed integer overflow                          | `sanitizerSelfTestOverflow`      | `signed-integer-overflow` |

`xrpld` then prints `The sanitizer self-test returned.`, unless a sanitizer stopped the process at
its finding. The report of LeakSanitizer comes after this line.

Use it to see if a report names functions and source files, and if a suppression matches them:

```bash
./xrpld --sanitizer
echo "race:sanitizerSelfTestRace" >/tmp/test.supp
TSAN_OPTIONS=suppressions=/tmp/test.supp ./xrpld --sanitizer
```

- UndefinedBehaviorSanitizer stops the process at its finding, and LeakSanitizer then reports
  nothing. A build with `address,undefinedbehavior` shows the leak only with
  `UBSAN_OPTIONS=halt_on_error=false`.
- ThreadSanitizer stops the process at its finding. A build with `thread,undefinedbehavior`
  shows the overflow only with `TSAN_OPTIONS=halt_on_error=false`.
- MemorySanitizer stops the process at its finding. A build with `memory,undefinedbehavior`
  shows the overflow only with `MSAN_OPTIONS=halt_on_error=false`.

A sanitizer names a function or a file, and applies a suppression that names one, only with the
debug info of the binary. A GCC build reads the debug info in the process. A Clang build also
needs a symbolizer on `PATH`. Without one of these, a frame of a report reads
`<null> <null> (xrpld+0x820bb0d)`.

- Every sanitizer of a Clang build uses `llvm-symbolizer`, but not under a versioned name such
  as `llvm-symbolizer-19`.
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
- **Covers**: Unsigned overflows in the standard library and in xrpld code that wraps by design, and a few other findings in third-party libraries
- More info [UBSan suppressions](https://clang.llvm.org/docs/SanitizerSpecialCaseList.html).

### [`tsan.supp`](../../sanitizers/suppressions/tsan.supp)

- **Purpose**: Suppress ThreadSanitizer warnings
- **Format**: `<type>:<pattern>` where pattern matches function/file names, and
  type is `race`, `deadlock`, `signal`, `mutex` or `called_from_lib`
- **Covers**: Findings in third-party libraries, and the data races and lock order inversions in
  xrpld code that the tests report. Each `deadlock` entry names its lock pair, so remove the entry
  with the fix
- **Matching**: A `race` or `deadlock` pattern is a part of the function name, the source path or
  the binary path of a frame, in the stack of an access or of a lock. The stack that created a
  thread is not compared
- **More info**: [ThreadSanitizer suppressions](https://github.com/google/sanitizers/wiki/ThreadSanitizerSuppressions)

### [`sanitizer-ignorelist.txt`](../../sanitizers/suppressions/sanitizer-ignorelist.txt)

- **Purpose**: Compile-time ignorelist for all sanitizers
- **Usage**: Passed via `-fsanitize-ignorelist=absolute/path/to/sanitizer-ignorelist.txt`
- **Format**: `<entity>:<glob>` (e.g. `src:*Workers.cpp`)
- **Note**: An entry above the first section applies to every sanitizer. An
  entry below a section header, such as `[address]`, applies to that sanitizer
  only.
- **Note**: A UBSan build with Clang gets a second ignorelist,
  `sanitizer-ignorelist-conan.txt` in the build folder. CMake generates it from
  the include folders of the Conan packages, and it turns the
  `unsigned-integer-overflow` check off for their headers.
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

## References

- [AddressSanitizer Wiki](https://github.com/google/sanitizers/wiki/AddressSanitizer)
- [AddressSanitizer Flags](https://github.com/google/sanitizers/wiki/AddressSanitizerFlags)
- [Container Overflow Detection](https://github.com/google/sanitizers/wiki/AddressSanitizerContainerOverflow)
- [UndefinedBehavior Sanitizer](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html)
- [ThreadSanitizer](https://github.com/google/sanitizers/wiki/ThreadSanitizerCppManual)
