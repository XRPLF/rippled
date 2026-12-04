#!/usr/bin/env python3
"""
Tests for build_pkg.py: the version a sanitizer package gets, the sanitizer
names it removes against those that cmake/XrplSanitizers.cmake defines, the
check that a variant names the sanitizer of the binary, the suppression files a
sanitizer package ships against those that CI tests with and those that the
build compiles in, and the packages a sanitizer package depends on.

Run directly (no test framework needed):
    ./package/test_build_pkg.py
or under pytest:
    pytest package/test_build_pkg.py
"""

import re
import sys
import tempfile
from pathlib import Path

import build_pkg as b

# What the binary of each sanitizer build appends to its version. Stated here
# and not read from build_pkg.py, so that a wrong name there fails a test.
REPORTED = {"asan": "ASAN", "ubsan": "UBSAN", "tsan": "TSAN"}
# What the build defines for a sanitizer that no config packages:
# MemorySanitizer, which needs Clang and an instrumented C++ library.
NOT_PACKAGED = {"MSAN"}
SANITIZERS_CMAKE = b.SRC_DIR / "cmake" / "XrplSanitizers.cmake"
BUILD_WORKFLOW = b.SRC_DIR / ".github" / "workflows" / "reusable-build-test-config.yml"


def test_sanitizer_names_are_those_the_build_defines() -> None:
    pattern = r'list\(APPEND sanitizers_list "(\w+)"\)'
    defined = set(re.findall(pattern, SANITIZERS_CMAKE.read_text()))
    assert (
        defined == set(REPORTED.values()) | NOT_PACKAGED
    ), f"{SANITIZERS_CMAKE} defines {defined}"
    assert b.SANITIZER_VARIANTS == {
        f"{compiler}-release-{sanitizer}": name
        for compiler in ("gcc", "clang")
        for sanitizer, name in REPORTED.items()
    }, b.SANITIZER_VARIANTS


def test_sanitizer_package_has_the_version_of_the_plain_package() -> None:
    # A Release build with a sanitizer reports its tag with the name of the
    # sanitizer appended to the build metadata.
    commit = "0123456789abcdef0123456789abcdef01234567"
    for reported, variant, channel, expected in (
        ("3.5.0+ASAN", "clang-release-asan", "stable", "3.5.0"),
        ("3.5.0-b1+UBSAN", "gcc-release-ubsan", "beta", "3.5.0~b1"),
        ("3.5.0-b1+hotfix1.TSAN", "clang-release-tsan", "beta", "3.5.0~b1+hotfix1"),
        (f"3.5.0-b1+{commit}.ASAN", "gcc-release-asan", "beta", f"3.5.0~b1+{commit}"),
        (
            "3.4.0-custom-1+fix-2.UBSAN",
            "clang-release-ubsan",
            "custom",
            "3.4.0~custom.1+fix.2",
        ),
        (f"{b.DEV_VERSION}+0123456.TSAN", "gcc-release-tsan", "develop", "0.0.0~dev"),
        # A variant without a sanitizer keeps all of its metadata.
        ("3.5.0-b1+hotfix1", "", "beta", "3.5.0~b1+hotfix1"),
        ("3.5.0", "assert", "stable", "3.5.0"),
    ):
        version = b.strip_sanitizers(reported, variant)
        assert b.package_version(version, channel) == expected, (reported, variant)


def test_variant_names_the_sanitizer_of_the_binary() -> None:
    def accepted(reported: str, variant: str) -> bool:
        try:
            b.strip_sanitizers(reported, variant)
        except AssertionError:
            return False
        return True

    for tag in ("3.5.0", "3.5.0-b1+hotfix1", f"{b.DEV_VERSION}+0123456"):
        for variant in ("", "assert"):
            assert b.strip_sanitizers(tag, variant) == tag, (tag, variant)
        for variant in b.SANITIZER_VARIANTS:
            name = REPORTED[variant.rpartition("-")[2]]
            separator = "." if "+" in tag else "+"
            stripped = b.strip_sanitizers(f"{tag}{separator}{name}", variant)
            assert stripped == tag, (tag, variant)
            # A binary without a sanitizer, or with another one.
            assert not accepted(tag, variant), (tag, variant)
            for other in set(REPORTED.values()) - {name}:
                assert not accepted(f"{tag}{separator}{other}", variant)
                assert not accepted(f"{tag}{separator}{other}.{name}", variant)
    for name in REPORTED.values():
        for variant in ("", "assert"):
            assert not accepted(f"3.5.0-b1+{name}", variant), (name, variant)


def test_sanitizer_package_ships_the_suppressions_that_ci_tests_with() -> None:
    # The build job passes each sanitizer its suppression file in one
    # 'include=...:suppressions=...' value. The package has to ship the same
    # files, all of them, under the same variables.
    pattern = r"(\w+)_OPTS?(?:IONS)?=\"?include=\$\{SUPP\}/[\w.-]+:suppressions=\$\{SUPP\}/([\w.-]+)"
    in_ci = {
        (f"{sanitizer}_OPTIONS", suppressions)
        for sanitizer, suppressions in re.findall(pattern, BUILD_WORKFLOW.read_text())
    }
    shipped = {
        entry for files in b.SANITIZER_SUPPRESSIONS.values() for entry in files.items()
    }
    assert in_ci and shipped == in_ci, (shipped, in_ci)
    assert set(b.SANITIZER_SUPPRESSIONS) == set(REPORTED.values())


def test_sanitizer_package_ships_the_suppressions_that_the_build_names() -> None:
    # cmake/XrplSanitizers.cmake compiles "suppressions='<directory>/<name>.supp'"
    # into the binary for each hook, with the directory from this argument. The
    # quotes keep a directory with a space in one value.
    cmake = SANITIZERS_CMAKE.read_text()
    variable = b.SANITIZER_DIR_ARG.removeprefix("-D").partition("=")[0]
    assert f"set({variable}" in cmake
    assert f"suppressions='${{{variable}}}/${{name}}.supp'" in cmake
    hooks = set(
        re.findall(r"^\s*add_sanitizer_default_hook\((\w+) ", cmake, re.MULTILINE)
    )
    shipped = {
        name.removesuffix(".supp")
        for files in b.SANITIZER_SUPPRESSIONS.values()
        for name in files.values()
    }
    assert hooks and shipped == hooks, (shipped, hooks)


def test_sanitizer_files_are_staged_and_named_for_the_version_probe() -> None:
    for variant in b.SANITIZER_VARIANTS:
        names = set(b.sanitizer_suppressions(variant).values())
        with tempfile.TemporaryDirectory() as directory:
            b.stage_sanitizer_suppressions(Path(directory), variant)
            staged = {path.name for path in (Path(directory) / "sanitizers").iterdir()}
        assert staged == names, variant

        # The probe runs before the package is installed, so each variable names
        # the file in the source tree.
        for variable, value in b.sanitizer_environment(variant).items():
            key, _, quoted = value.partition("=")
            assert key == "suppressions", (variant, variable)
            assert quoted[0] == quoted[-1] == "'", (variant, quoted)
            path = Path(quoted[1:-1])
            assert path.is_file() and path.name in names, (variant, path)


def test_sanitizer_binary_must_read_the_installed_files() -> None:
    variant = "clang-release-asan"
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "xrpld"
        options = [
            f"suppressions='{b.SANITIZER_DIR}/{name}'"
            for name in b.sanitizer_suppressions(variant).values()
        ]
        binary.write_bytes(b"\0".join(option.encode() for option in options))
        b.check_sanitizer_dir(binary, variant)

        # A binary that was built for another directory, and one that names
        # only one of its two files.
        for content in (
            "\0".join(options).replace(b.SANITIZER_DIR, "/src/sanitizers/suppressions"),
            options[0],
        ):
            binary.write_bytes(content.encode())
            try:
                b.check_sanitizer_dir(binary, variant)
            except AssertionError:
                continue
            raise AssertionError(content)


def test_only_a_sanitizer_package_depends_on_its_symbols_and_a_symbolizer() -> None:
    always = {"ca-certificates", "${shlibs:Depends}", "${misc:Depends}"}
    for variant in b.VARIANTS:
        name = b.package_name(variant)
        with tempfile.TemporaryDirectory() as directory:
            staged = Path(directory) / "debian"
            b.stage_debian(staged, name, variant)
            control = (staged / "control").read_text()

        # One blank line, between the source stanza and the binary stanza: a
        # second one would end the binary stanza early.
        assert control.count("\n\n") == 1, variant

        depends = re.search(r"^Depends:\n((?: .*\n)+)", control, re.MULTILINE)
        assert depends, variant
        added = {entry.strip() for entry in depends.group(1).split(",")} - always
        # The symbolizer is stated here and not read from build_pkg.py: only
        # the 'llvm' package installs 'llvm-symbolizer' under that name.
        expected = (
            {f"{name}-dbgsym (= ${{binary:Version}})", "llvm"}
            if variant in b.SANITIZER_VARIANTS
            else set()
        )
        assert added == expected, (variant, added)


def main() -> int:
    tests = sorted(
        (name, fn)
        for name, fn in globals().items()
        if name.startswith("test_") and callable(fn)
    )
    failed = 0
    for name, fn in tests:
        try:
            fn()
            print(f"PASS {name}")
        except Exception as exc:  # noqa: BLE001
            failed += 1
            print(f"FAIL {name}: {exc!r}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
