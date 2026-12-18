#!/usr/bin/env python3
"""
Tests for check_mypy_pins.py.

Run directly (no test framework needed):
    ./.github/scripts/test_check_mypy_pins.py
or under pytest:
    pytest .github/scripts/test_check_mypy_pins.py
"""

import sys

import check_mypy_pins as c

REQUIREMENTS = """\
mako==1.4.3 \\
    --hash=sha256:aa \\
    --hash=sha256:bb
    # via -r requirements.in
markupsafe==3.0.3 \\
    --hash=sha256:cc
    # via mako
PyParsing==3.3.3 \\
    --hash=sha256:dd
    # via -r requirements.in
"""


def config(*dependencies: str) -> str:
    deps = "".join(f"\n          - {d}" for d in dependencies)
    return f"""\
repos:
  - repo: https://github.com/pre-commit/mirrors-mypy
    rev: abc
    hooks:
      - id: mypy
        additional_dependencies:{deps}
      - id: mypy
        name: mypy (other)
        additional_dependencies: [types-PyYAML==6.0.12]
"""


def test_normalize_matches_the_names_of_pip() -> None:
    assert c.normalize("PyParsing") == "pyparsing"
    assert c.normalize("types_PyYAML") == "types-pyyaml"
    assert c.normalize("a.b__c") == "a-b-c"


def test_requirement_pins_skip_hashes_and_comments() -> None:
    assert c.requirement_pins(REQUIREMENTS) == {
        "mako": "1.4.3",
        "markupsafe": "3.0.3",
        "pyparsing": "3.3.3",
    }


def test_hook_dependencies_come_from_the_main_mypy_hook_only() -> None:
    assert c.hook_dependencies(config("mako==1.4.3", "pyparsing==3.3.3")) == [
        "mako==1.4.3",
        "pyparsing==3.3.3",
    ]


def test_equal_pins_pass() -> None:
    assert c.check(config("mako==1.4.3", "pyparsing==3.3.3"), REQUIREMENTS) == []


def test_a_transitive_package_need_not_be_pinned_in_the_hook() -> None:
    assert c.check(config("mako==1.4.3"), REQUIREMENTS) == []


def test_another_version_fails() -> None:
    errors = c.check(config("mako==1.4.2"), REQUIREMENTS)
    assert len(errors) == 1
    assert "mako==1.4.2" in errors[0]
    assert "mako==1.4.3" in errors[0]


def test_a_package_missing_from_the_file_fails() -> None:
    errors = c.check(config("pcpp==1.30"), REQUIREMENTS)
    assert len(errors) == 1
    assert "not pinned" in errors[0]


def test_a_dependency_without_a_pin_fails() -> None:
    errors = c.check(config("mako", "mako>=1.4"), REQUIREMENTS)
    assert len(errors) == 2
    assert all("name==version" in e for e in errors)


def test_names_are_compared_after_normalizing() -> None:
    assert c.check(config("pyparsing==3.3.3", "PyParsing==3.3.3"), REQUIREMENTS) == []


def test_the_files_of_this_repository_agree() -> None:
    assert c.main() == 0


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
