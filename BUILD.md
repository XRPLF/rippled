| :warning: **WARNING** :warning:                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| These instructions assume you have a C++ development environment ready with Git, Python, Conan, CMake, and a C++ compiler. For help setting one up on Linux, macOS, or Windows, [see this guide](./docs/build/environment.md).<br><br>These instructions also assume a basic familiarity with Conan and CMake. If you are unfamiliar with Conan, you can read our [crash course](./docs/build/conan.md) or the official [Getting Started][conan-getting-started] walkthrough. |

## Supported platforms

Building and testing are supported on Linux, macOS, and (best effort) Windows;
see [Supported development platforms](./docs/build/environment.md#supported-development-platforms).
Running `xrpld` is officially supported on Linux only;
see [Requirements](./docs/install.md#requirements).

## Steps

### Branches

For the latest set of untested features, or to contribute, choose the `develop`
branch.

```bash
git checkout develop
```

For a release or release candidate, check out its [tag](https://github.com/XRPLF/xrpld/releases), e.g.:

```bash
git checkout 3.4.0
```

See [RELEASING.md](./RELEASING.md) for how branches and releases are organized.

A build reports `0.0.0-dev` with its short commit hash as build metadata, e.g.
`0.0.0-dev+0123abc`. Only builds of a release, from a tag in CI or a versioned
Conan reference, report a release version. To use another version, set the
`FORCE_XRPLD_VERSION` environment variable when running CMake, e.g.
`FORCE_XRPLD_VERSION=3.4.0`.

### Set Up Conan

Once your [development environment](./docs/build/environment.md) is ready, set
Conan up for this repository:

```bash
./conan/init.sh
```

That installs our [`global.conf`](./conan/global.conf), our Conan
[profiles](./conan/profiles), and the `xrplf` remote that hosts some of our
dependencies. It honours `CONAN_HOME` and never deletes an existing Conan home,
so it is safe to re-run — it only overwrites the files it manages.

> [!TIP]
> In the [Nix development shell](./docs/build/nix.md#conan-configuration) this is
> already done for you: the script runs on entry.

You can inspect the resulting profile with `conan profile show`. If it is not
suitable for your environment, create a custom profile and pass it to Conan — see
[Advanced Conan configuration](./docs/build/advanced_conan.md).

### Set Up Ccache

To speed up repeated compilations, we recommend that you install
[ccache](https://ccache.dev), a tool that wraps your compiler so that it can
cache build objects locally.

On Linux and macOS, `ccache` is included in the [Nix development shell](./docs/build/nix.md).

#### Windows

You can install it using Chocolatey, i.e. `choco install ccache`. If you already
have Ccache installed, then `choco upgrade ccache` will update it to the latest
version. However, if you see an error such as:

```
terminate called after throwing an instance of 'std::bad_alloc'
      what():  std::bad_alloc
C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Microsoft\VC\v170\Microsoft.CppCommon.targets(617,5): error MSB6006: "cl.exe" exited with code 3.
```

then please install a specific version of Ccache that we know works, via: `choco
install ccache --version 4.11.3 --allow-downgrade`.

### Build and Test

1. Create a build directory and move into it.

   ```
   mkdir .build
   cd .build
   ```

   You can use any directory name. Conan treats your working directory as an
   install folder and generates files with implementation details.
   You don't need to worry about these files, but make sure to change
   your working directory to your build directory before calling Conan.

   **Note:** You can specify a directory for the installation files by adding
   the `install-folder` or `-if` option to every `conan install` command
   in the next step.

2. Use conan to generate CMake files for every configuration you want to build:

   ```
   conan install .. --output-folder . --build missing --settings build_type=Release
   conan install .. --output-folder . --build missing --settings build_type=Debug
   ```

   To build Debug, in the next step, be sure to set `-DCMAKE_BUILD_TYPE=Debug`

   For a single-configuration generator, e.g. `Unix Makefiles` or `Ninja`,
   you only need to run this command once.
   For a multi-configuration generator, e.g. `Visual Studio`, you may want to
   run it more than once.

   Each of these commands should also have a different `build_type` setting.
   A second command with the same `build_type` setting will overwrite the files
   generated by the first. You can pass the build type on the command line with
   `--settings build_type=$BUILD_TYPE` or in the profile itself,
   under the section `[settings]` with the key `build_type`.

3. Configure CMake and pass the toolchain file generated by Conan, located at
   `$OUTPUT_FOLDER/build/generators/conan_toolchain.cmake`.

   Single-config generators:

   Pass the CMake variable [`CMAKE_BUILD_TYPE`][build_type]
   and make sure it matches the one of the `build_type` settings
   you chose in the previous step.

   For example, to build Debug, in the next command, replace "Release" with "Debug"

   ```
   cmake -DCMAKE_TOOLCHAIN_FILE:FILEPATH=build/generators/conan_toolchain.cmake -DCMAKE_BUILD_TYPE=Release -Dxrpld=ON -Dtests=ON ..
   ```

   Multi-config generators:

   ```
   cmake -DCMAKE_TOOLCHAIN_FILE:FILEPATH=build/generators/conan_toolchain.cmake -Dxrpld=ON -Dtests=ON  ..
   ```

   **Note:** You can pass build options for `xrpld` in this step.

4. Build `xrpld`.

   For a single-configuration generator, it will build whatever configuration
   you passed for `CMAKE_BUILD_TYPE`. For a multi-configuration generator, you
   must pass the option `--config` to select the build configuration.

   Single-config generators:

   ```
   cmake --build . --parallel N
   ```

   Multi-config generators:

   ```
   cmake --build . --config Release --parallel N
   cmake --build . --config Debug --parallel N
   ```

   Replace the `--parallel` parameter N with the desired number of parallel jobs. A common starting point is half of the number of available CPU
   cores.

5. Test xrpld.

   Single-config generators:

   ```
   ./xrpld --unittest --unittest-jobs N
   ```

   Multi-config generators:

   ```
   ./Release/xrpld --unittest --unittest-jobs N
   ./Debug/xrpld --unittest --unittest-jobs N
   ```

   Replace the `--unittest-jobs` parameter N with the desired unit tests
   concurrency. Recommended setting is half of the number of available CPU
   cores.

   The location of `xrpld` binary in your build directory depends on your
   CMake generator. Pass `--help` to see the rest of the command line options.

## Code generation

The protocol wrapper classes in `include/xrpl/protocol_autogen/` are generated
from macro definition files in `include/xrpl/protocol/detail/`. If you modify
the macro files (e.g. `transactions.macro`, `ledger_entries.macro`) or the
generation scripts/templates in `codegen/`, you need to regenerate the
files:

```
cmake --build . --target setup_code_gen  # create venv and install dependencies (once)
cmake --build . --target code_gen        # regenerate code
```

The same targets are also available as a standalone project, which does not
need the dependencies to be configured first:

```
cmake -S codegen -B build/codegen
cmake --build build/codegen --target setup_code_gen
cmake --build build/codegen --target code_gen
```

The regenerated files should be committed alongside your changes. CI verifies
that they are up-to-date.

## Coverage report

The coverage report is intended for developers using GCC or Clang (including
Apple Clang). It is generated by the build target `coverage`, which is only
available when the `coverage` option is set, e.g. with `--options coverage=True`
in `conan` or `-Dcoverage=ON` in `cmake`.

Prerequisites for the coverage report:

- [gcovr tool][gcovr] (can be installed e.g. with [pip][python-pip])
- `gcov` for GCC or `llvm-cov` for Clang, usually installed with the compiler
- `Debug` build type

> [!NOTE]
> Clang coverage is not available in the [Nix development shell](./docs/build/nix.md#building-xrpld-in-the-nix-shell):
> its `clang` shells do not ship `llvm-cov`. Use a `gcc` shell instead (`.#gcc`,
> or `.#gcc-plain` on Linux), which provides a `gcov` matching its compiler.

To create a report:

1. Build the binaries, instrumented by the `coverage` option.
2. Run the tests one or more times. Each run adds to the coverage data collected
   in the build directory.
3. Build the `coverage` target, which runs `gcovr` on the collected data.

The instrumented binaries can also be used for regular development or testing,
at the cost of extra disk space and a small performance hit.

The report format is set by the `coverage_format` variable, one of
`html-details` (the default), `html`, `xml` (Cobertura), `json`, `lcov` or `txt`.
Additional `gcovr` arguments, e.g. to write more formats at once, can be passed
in the `coverage_extra_args` variable:

```
cd .build
conan install .. --output-folder . --build missing --settings build_type=Debug
cmake -DCMAKE_BUILD_TYPE=Debug -Dcoverage=ON -Dxrpld=ON -Dtests=ON -Dcoverage_format=html-details -Dcoverage_extra_args="--json coverage.json" -DCMAKE_TOOLCHAIN_FILE:FILEPATH=build/generators/conan_toolchain.cmake ..
cmake --build . --target coverage
```

The report is written to the build directory: to `coverage/index.html` for
`html-details`, and to `coverage.<format extension>` otherwise.

## Sanitizers

To build dependencies and xrpld with sanitizer instrumentation, set the
`SANITIZERS` environment variable when running `conan install` and use the `sanitizers` profile:

```bash
export SANITIZERS=address,undefinedbehavior

conan install .. --output-folder . --profile:all sanitizers --build missing --settings build_type=Debug
```

You can then build and test as usual, with the generated `xrpld` binary containing the sanitizer instrumentation. When you run it, it will report any sanitizer errors it detects in the console output.

See [Sanitizers docs](./docs/build/sanitizers.md) for more details.

## Options

With the Conan toolchain, the defaults of several options come from
[`conanfile.py`](./conanfile.py), where `tests` and `xrpld` are OFF.
Options passed with `-D` take precedence.

### What to build

| Option              | Default | Description                       |
| ------------------- | ------- | --------------------------------- |
| `xrpld`             | ON      | Build xrpld.                      |
| `tests`             | ON      | Build the tests.                  |
| `benchmark`         | ON      | Build the benchmarks.             |
| `rust`              | OFF     | Build the Rust crates.            |
| `validator_keys`    | OFF     | Build the `validator-keys` tool.  |
| `docs_only`         | OFF     | Configure only the `docs` target. |
| `BUILD_SHARED_LIBS` | OFF     | Build shared libraries (Linux).   |

#### Rust crates

The Rust crates in `crates/` are only part of the build when `rust` is ON. With
`-Drust=OFF` (the default) the `crates` directory is not added to the build, no
cxxbridge bindings are generated, and the C++ tests that exercise the Rust
interop are not compiled — so no Rust toolchain is needed. CI builds always pass
`-Drust=ON`.

The `rust` option also selects the SHA-256 and SHA-512 code in libxrpl. With
`-Drust=ON`, the hashers in `include/xrpl/protocol/digest.h` use the RustCrypto
`sha2` compression functions from `crates/digest`, which select the hardware code
for the CPU at run time. With `-Drust=OFF`, they use the low-level OpenSSL
functions. Both give the same digests.

With `-Drust=ON` you need one extra dependency: a Rust toolchain (`cargo`,
`rustc`) matching the channel pinned in
[`rust-toolchain.toml`](./rust-toolchain.toml), which compiles the crates and
generates the cxxbridge bindings. It is provided by the
[Nix development shell](./docs/build/nix.md), so `-Drust=ON` works there without
any extra setup; otherwise install it as described in
[Rust](./docs/build/environment.md#rust).

The crates also have their own Rust unit tests. Those are run with `cargo` and
need only the Rust toolchain, independently of CMake and of the `rust` option
(CI runs them with `cargo nextest`):

```bash
cargo test --manifest-path crates/Cargo.toml --workspace
```

### Compiling and linking

| Option           | Default | Description                            |
| ---------------- | ------- | -------------------------------------- |
| `assert`         | OFF     | Enable assertions in Release builds.   |
| `werr`           | OFF     | Treat warnings as errors.              |
| `wextra`         | ON      | Enable extra warnings.                 |
| `unity`          | OFF     | Do a unity build.                      |
| `static`         | ON      | Link `libstdc++` statically (Linux).   |
| `verify_headers` | ON      | Add the `verify-headers` target.       |
| `use_mold`       | ON      | Use `mold` if available (Linux).       |
| `use_lld`        | ON      | Use `lld` if available (Linux, Clang). |

On Linux, the first available enabled linker is used.
`CMAKE_LINKER_TYPE` overrides it.

[Unity builds][unity-build] may be faster for the first build (at the cost of much more
memory) since they concatenate sources into fewer translation units. Non-unity
builds may be faster for incremental builds, and can be helpful for detecting
`#include` omissions.

#### Verifying headers

The regular build only compiles `.cpp` files, so a header is only ever checked
through whatever translation unit happens to include it. A header that forgets
an `#include` is not caught as long as every `.cpp` that uses it includes its
missing dependency first. The `verify_headers` option (ON by default) adds a
`verify-headers` target that compiles every header on its own, which fails if a
header is not self-contained:

```bash
cmake --build . --target verify-headers
```

The per-header objects are excluded from the `all` target, so a normal build
never compiles them; they are built only through `verify-headers`. The generated
translation units do appear in `compile_commands.json`, so clang-tidy (and
clangd and IDEs) can lint each header on its own. Pass `-Dverify_headers=OFF` to
omit them entirely.

### Server features

| Option     | Default | Description                      |
| ---------- | ------- | -------------------------------- |
| `rocksdb`  | ON      | Enable the RocksDB backend.      |
| `jemalloc` | OFF     | Use `jemalloc` as the allocator. |

#### jemalloc

To use [`jemalloc`](https://jemalloc.net) instead of the system memory
allocator, enable the `jemalloc` option when running `conan install`, as
described in the [Allocator doc](./docs/Allocator.md).

### Instrumentation and analysis

| Option                   | Default        | Description                                         |
| ------------------------ | -------------- | --------------------------------------------------- |
| `coverage`               | OFF            | Instrument the build and add the `coverage` target. |
| `coverage_format`        | `html-details` | Format of the coverage report.                      |
| `coverage_extra_args`    |                | Extra `gcovr` arguments.                            |
| `perf`                   | OFF            | Keep frame pointers, for `perf`.                    |
| `profile`                | OFF            | Instrument for `gprof` (Linux).                     |
| `thread_safety_analysis` | OFF            | Enable Clang's thread safety analysis.              |
| `voidstar`               | OFF            | Enable Antithesis instrumentation.                  |

### Debugging and testing

| Option                       | Default     | Description                                |
| ---------------------------- | ----------- | ------------------------------------------ |
| `UNIT_TEST_REFERENCE_FEE`    | 10          | Reference fee in the unit tests.           |
| `single_io_service_thread`   | OFF         | Run the I/O context on one thread.         |
| `beast_no_unit_test_inline`  | OFF         | Keep unit tests out of the global table.   |
| `boost_show_deprecated`      | OFF         | Disable the deprecated Boost APIs.         |
| `TRUNCATED_THREAD_NAME_LOGS` | ON in Debug | Warn about truncated thread names (Linux). |

## Troubleshooting

### Conan

After any updates or changes to dependencies, you may need to do the following:

1. Remove your build directory.
2. Remove individual libraries from the Conan cache, e.g.

   ```bash
   conan remove 'grpc/*'
   ```

   **or**

   Remove all libraries from Conan cache:

   ```bash
   conan remove '*'
   ```

3. Re-run [conan export](./docs/build/advanced_conan.md#patched-recipes) if needed.
4. [Regenerate lockfile](./docs/build/advanced_conan.md#conan-lockfile).
5. Re-run [conan install](#build-and-test).

If you are using the Nix development shell, whether prebuilt Conan binaries apply
depends on your platform — see
[Prebuilt packages](./docs/build/nix.md#prebuilt-packages).

#### ERROR: Package not resolved

If you're seeing an error like `ERROR: Package 'snappy/1.1.10' not resolved: Unable to find 'snappy/1.1.10#968fef506ff261592ec30c574d4a7809%1756234314.246' in remotes.`,
please [set Conan up](#set-up-conan) so the `xrplf` remote is configured, or re-run `conan export` for [patched recipes](./docs/build/advanced_conan.md#patched-recipes).

### `protobuf/port_def.inc` file not found

If `cmake --build .` results in an error due to a missing a protobuf file, then
you might have generated CMake files for a different `build_type` than the
`CMAKE_BUILD_TYPE` you passed to Conan.

```
/xrpld/.build/pb-xrpl.libpb/xrpl/proto/xrpl.pb.h:10:10: fatal error: 'google/protobuf/port_def.inc' file not found
   10 | #include <google/protobuf/port_def.inc>
      |          ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
1 error generated.
```

For example, if you want to build Debug:

1. For conan install, pass `--settings build_type=Debug`
2. For cmake, pass `-DCMAKE_BUILD_TYPE=Debug`

[conan-getting-started]: https://docs.conan.io/en/latest/getting_started.html
[unity-build]: https://en.wikipedia.org/wiki/Unity_build
[gcovr]: https://gcovr.com/en/stable/getting-started.html
[python-pip]: https://packaging.python.org/en/latest/guides/installing-using-pip-and-virtual-environments/
[build_type]: https://cmake.org/cmake/help/latest/variable/CMAKE_BUILD_TYPE.html
