#!/usr/bin/env python3
"""
Tests for build_pkg.py: the version a sanitizer package gets, the sanitizer
names it removes against those that cmake/XrplSanitizers.cmake defines, and
the check that a variant names the sanitizer of the binary.

Run directly (no test framework needed):
    ./package/test_build_pkg.py
or under pytest:
    pytest package/test_build_pkg.py
"""

import re
import sys

import build_pkg as b

# What the binary of each sanitizer build appends to its version. Stated here
# and not read from build_pkg.py, so that a wrong name there fails a test.
REPORTED = {"asan": "ASAN", "ubsan": "UBSAN", "tsan": "TSAN"}
SANITIZERS_CMAKE = b.SRC_DIR / "cmake" / "XrplSanitizers.cmake"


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


def test_variant_names_the_sanitizer_of_the_binary() -> None:
    def accepted(reported: str, variant: str) -> bool:
        try:
            b.check_sanitizers(reported, variant)
        except AssertionError:
            return False
        return True

    for tag in ("3.5.0", "3.5.0-b1+hotfix1", f"{b.DEV_VERSION}+0123456.DEBUG"):
        for variant in ("", "assert"):
            assert accepted(tag, variant), (tag, variant)
        for variant in b.SANITIZER_VARIANTS:
            name = REPORTED[variant.rpartition("-")[2]]
            separator = "." if "+" in tag else "+"
            assert accepted(f"{tag}{separator}{name}", variant), (tag, variant)
            # A binary without a sanitizer, or with another one.
            assert not accepted(tag, variant), (tag, variant)
            for other in set(REPORTED.values()) - {name}:
                assert not accepted(f"{tag}{separator}{other}", variant)
                assert not accepted(f"{tag}{separator}{other}.{name}", variant)
    for name in REPORTED.values():
        for variant in ("", "assert"):
            assert not accepted(f"3.5.0-b1+{name}", variant), (name, variant)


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
