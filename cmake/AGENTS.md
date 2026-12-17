# AGENTS.md — CMake

Applies to every CMake file in the repository:
the modules in this directory, the top-level `CMakeLists.txt`,
and the `CMakeLists.txt` files under `src/`, `crates/` and `codegen/`.
See [ARCHITECTURE.md](../ARCHITECTURE.md) for what lives where.

## Layout

- `cmake/` holds reusable modules only.
  Targets are defined in the `CMakeLists.txt` next to their sources.
- `cmake/shared/` holds the modules shared with Clio.
  Keep them project-independent:
  they may only include each other,
  and must not use `xrpl_` names or the options from `Options.cmake`,
  except `coverage`, which Clio has too.
- `codegen/CMakeLists.txt` is also a standalone project,
  so it must not use the modules in `cmake/`.

## Modules

- Start every module with `include_guard(GLOBAL)`.
- Include the modules only from the top-level `CMakeLists.txt` and from other modules,
  never from the `CMakeLists.txt` files in subdirectories:
  a module's variables exist only in the directory that includes it first and below.
- A module includes the modules it uses,
  instead of relying on the order in which the top-level `CMakeLists.txt` includes them.
- Name modules after what they do, in PascalCase, without an `Xrpl` prefix.
- Prefix this project's functions with `xrpl_`,
  and its internal targets with `xrpl.` (for example `xrpl.libxrpl.basics`).
  Targets that people build by name, such as `xrpld`, `xrpl_tests`, `docs` or `coverage`, keep plain names.
- Use `snake_case` for local variables and options.
- Add a stub for every new function to [`.gersemi/definitions.cmake`](../.gersemi/definitions.cmake),
  so that `gersemi` formats its calls.

## Conventions

- The minimum is CMake 4.0.
  Use its features (`cmake_path`, `CMAKE_LINKER_TYPE`, `CMAKE_MSVC_RUNTIME_LIBRARY`, ...)
  instead of workarounds and policy settings.
- Detect the compiler, OS, architecture and CI with the `is_*` variables from `CompilationEnv`,
  not with `CMAKE_CXX_COMPILER_ID`, `WIN32`, `APPLE` or `$ENV{CI}`.
- Use `PROJECT_SOURCE_DIR`/`PROJECT_BINARY_DIR`,
  or `CMAKE_CURRENT_*` for directory-local paths.
  `CMAKE_SOURCE_DIR`/`CMAKE_BINARY_DIR` are only for the shared modules that need the top-level tree.
- Only Debug and Release builds are supported.
  Use `$<CONFIG:...>` to depend on the configuration,
  so that multi-config generators work too.
- Define options, and check that their combinations are valid, in `Options.cmake`,
  then list them in the matching table of the [BUILD.md options](../BUILD.md#options).
  The shared modules define their own options.
- Put each setting where it belongs:
  - flags for every target, third-party ones included, go in `Settings.cmake`
    (`add_compile_options` and similar);
  - flags only for xrpld's own code go on the `xrpl.options` target;
  - third-party libraries go on the `xrpl.dependencies` target.
- All dependencies come from Conan.
  Find the libraries that libxrpl and xrpld link in `Dependencies.cmake`;
  find the packages that only tests, benchmarks or tools use where they are used.
  The only exceptions are the validator-keys tool, fetched with `FetchContent`,
  and the Antithesis SDK for `voidstar`, vendored in `external/`.
- Clang applies warning flags in order, with the last one winning,
  so every `-Wno-*` must come after the flag that enables that warning.
- Quote paths.
- Pass `VERBATIM` to every custom command and custom target that runs a command.
- Pass `CONFIGURE_DEPENDS` to `file(GLOB...)` calls that collect source files.

## Checking a change

Format and lint with `prek run --files <files>` (`gersemi` and `cspell`).
Then configure in a fresh build directory, build,
and run `cmake --build . --target verify-headers`.
Also configure the variants your change affects,
for example `-Dcoverage=ON`, `-Dunity=ON`, `-Ddocs_only=ON` or a sanitizer build.
