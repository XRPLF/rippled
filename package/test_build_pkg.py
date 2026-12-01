#!/usr/bin/env python3
"""
Tests for build_pkg.py: the version a sanitizer package gets, the sanitizer
names it removes against those that cmake/XrplSanitizers.cmake defines, and the
runtime options a sanitizer package ships against those that CI tests with.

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
SANITIZERS_CMAKE = b.SRC_DIR / "cmake" / "XrplSanitizers.cmake"
BUILD_WORKFLOW = b.SRC_DIR / ".github" / "workflows" / "reusable-build-test-config.yml"


def test_sanitizer_names_are_those_the_build_defines() -> None:
    pattern = r'list\(APPEND sanitizers_list "(\w+)"\)'
    defined = set(re.findall(pattern, SANITIZERS_CMAKE.read_text()))
    assert defined == set(REPORTED.values())
    assert b.SANITIZER_METADATA == REPORTED


def test_sanitizer_package_has_the_version_of_the_plain_package() -> None:
    # A Release build without a sanitizer reports the tag as it is. A sanitizer
    # build appends its name to the build metadata.
    for tag, channel in (
        ("3.5.0", "stable"),
        ("3.5.0-b1", "beta"),
        ("3.5.0-b1+hotfix1", "beta"),
        ("3.5.0-b1+ASAN", "beta"),
        ("3.5.0-b1+fix.TSAN", "beta"),
        ("3.5.0-b1+0123456789abcdef0123456789abcdef01234567", "beta"),
        ("3.4.0-custom-1+fix2", "custom"),
        (f"{b.DEV_VERSION}+0123456", "develop"),
    ):
        for variant in b.SANITIZER_VARIANTS:
            name = REPORTED[variant.rpartition("-")[2]]
            reported = tag + ("." if "+" in tag else "+") + name
            version = b.without_sanitizer_metadata(reported, variant)
            assert version == tag, (tag, variant)
            assert b.package_version(version, channel) == b.package_version(
                tag, channel
            ), (tag, variant)


def test_sanitizer_package_ships_the_options_that_ci_tests_with() -> None:
    # The build job passes each sanitizer its option file and its suppression
    # file in one 'include=...:suppressions=...' value. The package has to name
    # the same pairs, all of them, under the same variables.
    pattern = r"(\w+)_OPTS?(?:IONS)?=\"?include=\$\{SUPP\}/([\w.-]+):suppressions=\$\{SUPP\}/([\w.-]+)"
    in_ci = {
        (f"{sanitizer}_OPTIONS", options, suppressions)
        for sanitizer, options, suppressions in re.findall(
            pattern, BUILD_WORKFLOW.read_text()
        )
    }
    shipped = {entry for entries in b.SANITIZER_OPTIONS.values() for entry in entries}
    assert in_ci and shipped == in_ci, (shipped, in_ci)
    assert set(b.SANITIZER_OPTIONS) == set(REPORTED)


def test_sanitizer_drop_in_names_the_files_that_are_staged() -> None:
    for variant in b.SANITIZER_VARIANTS:
        with tempfile.TemporaryDirectory() as directory:
            dest = Path(directory)
            b.stage_sanitizer_options(dest, variant)
            staged = {path.name for path in (dest / "sanitizers").iterdir()}
            drop_in = (dest / b.SANITIZER_DROP_IN).read_text()

        assignments = re.findall(r"^Environment=(\w+)=(.+)$", drop_in, re.MULTILINE)
        sanitizer = variant.rpartition("-")[2]
        assert [variable for variable, _ in assignments] == [
            variable for variable, _, _ in b.SANITIZER_OPTIONS[sanitizer]
        ], variant
        named = set()
        for _, value in assignments:
            for option in value.split(":"):
                key, _, path = option.partition("=")
                assert key in ("include", "suppressions"), (variant, option)
                assert path.startswith(f"{b.SANITIZER_DIR}/"), (variant, option)
                named.add(Path(path).name)
        assert named == staged, variant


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
        except AssertionError as exc:
            failed += 1
            print(f"FAIL {name}: {exc!r}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
