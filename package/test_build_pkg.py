#!/usr/bin/env python3
# cspell:words nostrip
"""
Tests for build_pkg.py.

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
REPORTED = {"asan": "ASAN", "ubsan": "UBSAN", "tsan": "TSAN", "msan": "MSAN"}
SANITIZERS_CMAKE = b.SRC_DIR / "cmake" / "Settings.cmake"


def test_sanitizer_names_are_those_the_build_defines() -> None:
    pattern = r'list\(APPEND sanitizers_list "(\w+)"\)'
    defined = set(re.findall(pattern, SANITIZERS_CMAKE.read_text()))
    assert defined == set(REPORTED.values()), f"{SANITIZERS_CMAKE} defines {defined}"
    assert b.SANITIZER_VARIANTS == {
        f"{compiler}-release-{sanitizer}": name
        for compiler in ("gcc", "clang")
        for sanitizer, name in REPORTED.items()
        if (compiler, sanitizer) != ("gcc", "msan")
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


def test_only_a_sanitizer_package_depends_on_a_symbolizer() -> None:
    always = {"ca-certificates", "${shlibs:Depends}", "${misc:Depends}"}
    for variant in b.VARIANTS:
        name = b.package_name(variant)
        with tempfile.TemporaryDirectory() as directory:
            staged = Path(directory) / "debian"
            b.stage_debian(staged, name)
            control = (staged / "control").read_text()
            overrides = (staged / f"{name}.lintian-overrides").read_text()

        # A second blank line would end the binary stanza early.
        assert control.count("\n\n") == 1, variant

        depends = re.search(r"^Depends:\n((?: .*\n)+)", control, re.MULTILINE)
        assert depends, variant
        added = {entry.strip() for entry in depends.group(1).split(",")} - always
        # The names are literal, so that a wrong name in build_pkg.py fails.
        expected = {"llvm"} if variant in b.SANITIZER_VARIANTS else set()
        assert added == expected, (variant, added)
        # Its binaries keep their symbols, which lintian reports.
        unstripped = f"{name}: unstripped-binary-or-object [usr/bin/*]\n"
        assert (unstripped in overrides) == (variant in b.SANITIZER_VARIANTS), variant


def test_only_a_sanitizer_package_keeps_its_symbols() -> None:
    for variant in b.VARIANTS:
        expected = "nostrip" if variant in b.SANITIZER_VARIANTS else ""
        assert b.deb_build_options(variant) == expected, variant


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
