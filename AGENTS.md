# AGENTS.md

This file provides guidance to AI coding agents (Claude Code, and other AGENTS.md-compatible tools) when working with code in this repository.

## Build

For the build steps, CMake options, and protocol codegen commands, see [BUILD.md](./BUILD.md) (`## Steps`, `## Options`, `## Code generation`). Nix development shells are available in the repo (not required) — see [docs/build/nix.md](./docs/build/nix.md) for setup and variants.

Rust crate tests (independent of the CMake build): `cargo test --manifest-path crates/Cargo.toml --workspace` (CI uses `cargo nextest`).

## Testing

The legacy unit tests under `src/test/` are a custom framework (derived from Beast, not Boost.Test/GTest/Catch) built into the `xrpld` binary; see [CONTRIBUTING.md](./CONTRIBUTING.md#unit-tests) for the basic invocation. The gtest suites under `src/tests/` build into the separate `xrpl_tests` and `xrpld_tests` binaries (run with `--gtest_filter=...`). Notes not covered there:

- A suite's `--unittest` name is built from the arguments to its `BEAST_DEFINE_TESTSUITE`/`BEAST_DEFINE_TESTSUITE_PRIO` macro (usually at the bottom of the test file), in reverse order and joined with `.`: `BEAST_DEFINE_TESTSUITE(Credentials, app, xrpl)` → `xrpl.app.Credentials`.
- `--unittest-arg=<string>` passes one string to every suite that runs; a suite reads it with `arg()` and interprets it itself. Only a few suites use it (e.g. `TheoreticalQuality`, the nodestore `import` test); for the rest it has no effect.
- Tests that run offline in under a minute should be automatic `--unittest` suites; anything else is a manual/integration test.
- Before you add a new test, search `src/test/` and `src/tests/` for a suite that already covers the same feature or code path. If one exists, add the test there, even if that suite uses the legacy Beast framework under `src/test/` (see [src/test/AGENTS.md](./src/test/AGENTS.md) for conventions specific to that directory). Otherwise, write it using `gtest` under `src/tests/`, and fall back to `src/test/` only if `gtest` isn't possible. `tests/` (top-level) holds integration tests exercised against `libxrpl`/`xrpld`.

## Lint/Format

See [CONTRIBUTING.md](./CONTRIBUTING.md#pre-commit-hooks) for `pre-commit` setup and [docs/cpp/clang-tidy.md](./docs/cpp/clang-tidy.md) for `clang-tidy` (opt-in, needs local `clang-tidy` and generated headers).

## Code Style

C++ conventions: see [docs/cpp/guidelines.md](./docs/cpp/guidelines.md).
Formatting: see [docs/cpp/formatting.md](./docs/cpp/formatting.md).
`XRPL_ASSERT`/`UNREACHABLE` contracts: see [docs/cpp/antithesis.md](./docs/cpp/antithesis.md).
Commit messages: see [CONTRIBUTING.md](./CONTRIBUTING.md#good-commit-messages).
CMake files: see [cmake/AGENTS.md](./cmake/AGENTS.md).

Comment rules: see [docs/cpp/guidelines.md](./docs/cpp/guidelines.md#comments); they apply to comments in any language.

## Pull requests

The "Trivial" label means a PR needs one approval instead of two (see [CONTRIBUTING.md](./CONTRIBUTING.md#ready-to-merge)). Suggest it only when a wrong change would be obvious to a reviewer and cannot alter transaction, ledger, consensus, or peer-protocol behavior. Typical cases: CI, build, and tooling changes; docs and comments; typo fixes; clang-tidy and formatting changes; renames; removal of unused code or legacy tests; test-only changes; and version bumps. Do not suggest it for a change that alters runtime behavior in `src/xrpld/` or `src/libxrpl/`, even a small one: bug fixes, new validation or error paths, amendment registration, enabling, or retirement, and invariant changes. Dependabot PRs use the "Dependencies" label instead. PR size does not decide the label: large mechanical renames and dead-code removals qualify, and a 5-line fix to transaction logic does not. If you are unsure, do not suggest the label. A maintainer applies it.

### Stacked PRs

A stack is a list of PRs in which each PR is based on the PR before it: its base branch is the head branch of that PR. The first PR is based on the target branch, such as `develop`. GitHub numbers the PRs of a stack from 1, which is the first PR.

In a stack, the CI builds each configuration for one PR at a time, in the order in which the builds arrive, so that a build can reuse the ccache objects of the builds before it. When a build or a check of a PR fails, the CI cancels the runs of all later PRs in the stack, because they must be rebased onto the fix commit, which starts new runs for them. A run only gets this behavior when its PR is already in a stack, and adding a PR to a stack does not start a new run. To make the first PR build first:

1. Create each new PR as a draft, both when you create a stack and when you add a PR to an existing stack. The CI does not build a draft PR unless it has the "Draft CI", "Merge CI" or "Full CI" label. Any of these commands does this:
   - `gh pr create --draft --base <branch-of-the-previous-PR>`. A PR made this way is not in a stack yet. Put it in one with `gh stack link <first-PR> <second-PR> ...` for a new stack, or with `gh stack link <stack-number> <PR>` to add it after the last PR of an existing stack.
   - `gh stack submit --auto`, for a new stack. It pushes the branches, creates draft PRs and links them as a stack.
   - `gh stack link <stack-number> <branch>`, to add a PR after the last PR of an existing stack. It pushes the branch, creates the PR as a draft and adds it to the stack.
2. When a PR is in the stack, mark it ready for review with `gh pr ready`, or add the "Draft CI", "Merge CI" or "Full CI" label. When you do this on more than one PR of a stack, or add or remove any other label on more than one PR, do it for one PR at a time, from the first PR to the last. A label change starts a new build on a PR that is ready for review, and on a draft PR that has, or gets, the "Draft CI", "Merge CI" or "Full CI" label.
3. When you push new commits to a stack, push one branch at a time with `git push`, from the first PR to the last. Do not use `gh stack push`, `gh stack submit` or `gh stack sync` for this, because they push all branches together.
4. Wait at least 30 seconds after each push, each `gh pr ready` and each label change in steps 1 to 3, before you do the next one.

## Architecture

See [ARCHITECTURE.md](./ARCHITECTURE.md) for the directory-by-directory map of the codebase.

## Naming

The project, the server, and its binary are named `xrpld`. Use `xrpld` in new code, comments, and docs.

## Keeping docs current

When you add or change a convention, or touch a subsystem that has its own `AGENTS.md`, `README.md`, or `ARCHITECTURE.md`, update that documentation in the same change rather than leaving it stale.
