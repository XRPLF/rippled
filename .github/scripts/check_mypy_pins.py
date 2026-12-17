#!/usr/bin/env python3
"""
Checks that every dependency that the main mypy hook of .pre-commit-config.yaml
pins is pinned to the same version in cmake/scripts/codegen/requirements.txt.
The main hook is the one that keeps the default name "mypy". The other mypy
hooks have their own names and their own dependencies.

The hook needs these dependencies to check the code generators with the types
of the packages that they use. Pre-commit cannot read the requirements file
itself, so the hook repeats the versions and this check keeps them equal.

Usage:
    ./.github/scripts/check_mypy_pins.py
"""

import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
CONFIG = ROOT / ".pre-commit-config.yaml"
REQUIREMENTS = ROOT / "cmake/scripts/codegen/requirements.txt"

# A pinned dependency, as "name==version". The requirements file also has
# hash and "# via" lines, which do not match.
PIN = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)==(\S+?)(?:\s|\\|$)")


def normalize(name: str) -> str:
    """Gives the form of a package name that pip compares.

    @param name A package name, with any case and any of "-", "_" and ".".
    @return The name in lowercase, with each run of those characters as one "-".
    """
    return re.sub(r"[-_.]+", "-", name).lower()


def requirement_pins(text: str) -> dict[str, str]:
    """Reads the pinned versions of a requirements file.

    @param text The content of the requirements file.
    @return The version of each pinned package, by normalized name.
    """
    pins: dict[str, str] = {}
    for line in text.splitlines():
        match = PIN.match(line)
        if match:
            pins[normalize(match.group(1))] = match.group(2)
    return pins


def hook_dependencies(config_text: str) -> list[str]:
    """Reads the extra dependencies of the main mypy hook of a pre-commit config.

    @param config_text The content of the pre-commit configuration.
    @return The `additional_dependencies` entries of every hook with the id
        "mypy" and no other name, in the order of the file.
    """
    config = yaml.safe_load(config_text)
    return [
        dependency
        for repo in config["repos"]
        for hook in repo["hooks"]
        if hook["id"] == "mypy" and "name" not in hook
        for dependency in hook.get("additional_dependencies", [])
    ]


def check(config_text: str, requirements_text: str) -> list[str]:
    """Compares the pins of the main mypy hook with those of the requirements file.

    @param config_text The content of the pre-commit configuration.
    @param requirements_text The content of the requirements file.
    @return One message for each dependency of a hook that is not pinned with
        "==", is not in the requirements file, or has another version there.
        The list is empty when all pins agree.
    """
    required = requirement_pins(requirements_text)
    errors: list[str] = []
    for dependency in hook_dependencies(config_text):
        match = PIN.match(dependency)
        if not match:
            errors.append(f"{dependency}: pin the dependency with 'name==version'")
            continue
        name, version = normalize(match.group(1)), match.group(2)
        if name not in required:
            errors.append(f"{dependency}: not pinned in {REQUIREMENTS.name}")
        elif required[name] != version:
            errors.append(
                f"{dependency}: {REQUIREMENTS.name} pins {name}=={required[name]}"
            )
    return errors


def main() -> int:
    """Runs the check on the files of this repository.

    @return 0 when all pins agree, otherwise 1.
    """
    errors = check(
        CONFIG.read_text(encoding="utf-8"), REQUIREMENTS.read_text(encoding="utf-8")
    )
    for error in errors:
        print(f"::error file={CONFIG.relative_to(ROOT)}::{error}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
