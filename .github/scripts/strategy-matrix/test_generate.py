#!/usr/bin/env python3
"""
Tests for generate.py: the event rules, and invariants over the JSON files.

Run directly (no test framework needed):
    ./.github/scripts/strategy-matrix/test_generate.py
or under pytest:
    pytest .github/scripts/strategy-matrix/test_generate.py
"""

import dataclasses
import importlib.util
import json
import re
import sys
from types import ModuleType
from typing import Any

import generate as g

LINUX = g.LinuxFile.load(g.config_file(g.LINUX))
PLATFORMS = [g.PlatformFile.load(g.config_file(p)) for p in (g.MACOS, g.WINDOWS)]
EVENTS = tuple(g.Event)
MERGE_EVENTS = (g.Event.READY_TO_MERGE, g.Event.MERGE_GROUP, g.Event.PUSH)
# The release chain and the sanitizer chain of a tag, which run in one workflow run.
TAG_EVENTS = (g.Event.TAG, g.Event.TAG_SANITIZERS)
CONFIGS = [c for cfgs in LINUX.configs.values() for c in cfgs] + [
    c for pf in PLATFORMS for c in pf.configs
]
PACKAGE_WORKFLOW = g.THIS_DIR.parents[1] / "workflows" / "reusable-package.yml"
INSTALL_WORKFLOW = (
    g.THIS_DIR.parents[1] / "workflows" / "reusable-package-test-install.yml"
)
SRC_DIR = g.THIS_DIR.parents[2]
BUILD_PKG = SRC_DIR / "package" / "build_pkg.py"
SUPPRESSIONS_DIR = SRC_DIR / "sanitizers" / "suppressions"
MAIN_SOURCE = SRC_DIR / "src" / "xrpld" / "app" / "main" / "Main.cpp"


def downloaded_by_name() -> set[str]:
    """Name the configs whose build artifact the packaging workflow downloads by
    a literal name, such as the voidstar binary for its Docker image, without
    the "xrpld-" artifact prefix.
    """
    pattern = r"^\s*name: xrpld-([a-z0-9-]+)\s*$"
    names = set(re.findall(pattern, PACKAGE_WORKFLOW.read_text(), re.MULTILINE))
    assert names
    return names


def load_build_pkg() -> ModuleType:
    """Load build_pkg.py, the script that the package job passes each variant to."""
    spec = importlib.util.spec_from_file_location("build_pkg", BUILD_PKG)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_names(event: g.Event) -> list[str]:
    entries = g.expand_linux_matrix(LINUX, event)
    for pf in PLATFORMS:
        entries += g.expand_platform_matrix(pf, event)
    return [e.config_name for e in entries]


def packaged(event: g.Event) -> list[g.PackagingEntry]:
    """Generate the packaging matrix of linux.json for an event."""
    return g.expand_linux_packaging(LINUX, event)


def published(event: g.Event) -> set[str]:
    """Name the packages of linux.json that an event can publish."""
    return {e.package_name for e in packaged(event) if e.publish}


def packages_plain_deb(event: g.Event) -> bool:
    """Tell if an event packages the plain DEB, which the Docker job needs."""
    return any(
        e.package_type == "deb" and e.package_name == g.BASE_NAME
        for e in packaged(event)
    )


def linux_config(**overrides: Any) -> g.LinuxConfig:
    fields: dict[str, Any] = {
        "compiler": ["gcc"],
        "build_type": ["Release"],
        "arch": ["amd64"],
        "events": [g.Event.PUSH],
    }
    return g.LinuxConfig(**{**fields, **overrides})


WITH_VALIDATOR_KEYS = {"extra_cmake_args": g.VALIDATOR_KEYS_ARG}
IMAGES = g.LinuxImages(
    build="ghcr.io/xrplf/xrpld/nix-{distro}:tag",
    package="ghcr.io/xrplf/xrpld/packaging-{distro}:tag",
)


def rejected(**overrides: Any) -> bool:
    try:
        linux_config(**overrides)
    except AssertionError:
        return True
    return False


# --- event rules --------------------------------------------------------------


def test_pull_request_labels() -> None:
    event = g.matrix_event
    assert event(g.Event.PULL_REQUEST, [], g.RefType.BRANCH) == g.Event.PULL_REQUEST
    assert (
        event(g.Event.PULL_REQUEST, ["Bug"], g.RefType.BRANCH) == g.Event.PULL_REQUEST
    )
    assert (
        event(g.Event.PULL_REQUEST, [g.READY_TO_MERGE_LABEL], g.RefType.BRANCH)
        == g.Event.READY_TO_MERGE
    )
    assert (
        event(g.Event.PULL_REQUEST, [g.MERGE_GROUP_LABEL], g.RefType.BRANCH)
        == g.Event.MERGE_GROUP
    )
    both = [g.READY_TO_MERGE_LABEL, g.MERGE_GROUP_LABEL]
    assert event(g.Event.PULL_REQUEST, both, g.RefType.BRANCH) == g.Event.MERGE_GROUP
    assert (
        event(g.Event.PULL_REQUEST, both[::-1], g.RefType.BRANCH) == g.Event.MERGE_GROUP
    )


def test_other_events_ignore_labels() -> None:
    for event in g.GITHUB_EVENTS:
        if event != g.Event.PULL_REQUEST:
            assert (
                g.matrix_event(event, [g.MERGE_GROUP_LABEL], g.RefType.BRANCH) == event
            )


def test_push_of_a_tag() -> None:
    assert g.matrix_event(g.Event.PUSH, [], g.RefType.TAG) == g.Event.TAG
    assert g.matrix_event(g.Event.PUSH, [], g.RefType.BRANCH) == g.Event.PUSH


def test_events_list_is_read_as_events() -> None:
    # A StrEnum member equals its value, so compare the types, not the lists.
    platform: dict[str, Any] = {"build_type": ["Release"], "events": ["tag"]}
    for cfg in (linux_config(events=["push"]), g.PlatformConfig(**platform)):
        assert [type(e) for e in cfg.events] == [g.Event], cfg


def test_events_list_is_checked() -> None:
    assert rejected(events=[])
    assert rejected(events=["bogus"])
    assert rejected(events=[g.Event.PUSH, "full_build"])
    assert not rejected(events=list(g.Event))


def packaging(configs: dict[str, list[g.LinuxConfig]]) -> list[g.PackagingEntry] | None:
    """Generate the packaging matrix of 'configs' for a push.

    @param configs The configs of each distro, as linux.json lists them.
    @return The packaging entries, or None if the generator rejects 'configs'.
    """
    try:
        linux = g.LinuxFile(image=IMAGES, configs=configs)
        return g.expand_linux_packaging(linux, g.Event.PUSH)
    except AssertionError:
        return None


def test_package_map_is_checked() -> None:
    assert not rejected(package={}, events=[g.Event.SCHEDULE], **WITH_VALIDATOR_KEYS)
    assert rejected(package={}, build_type=["Debug", "Release"], **WITH_VALIDATOR_KEYS)


def test_packaged_config_builds_validator_keys() -> None:
    # Packaging downloads the validator-keys artifact, which the build job
    # uploads only for a config that passes the argument.
    assert rejected(package={}, events=[g.Event.TAG])
    assert rejected(package={}, events=[g.Event.TAG], extra_cmake_args="-Dassert=ON")
    assert not rejected(package={}, events=[g.Event.TAG], **WITH_VALIDATOR_KEYS)


def test_distro_picks_the_package_format_and_image() -> None:
    plain = linux_config(package={}, **WITH_VALIDATOR_KEYS)
    entries = packaging({"debian": [plain], "rhel": [plain]})
    assert entries is not None
    assert [(e.package_type, e.package_name, e.image) for e in entries] == [
        ("deb", "xrpld", "ghcr.io/xrplf/xrpld/packaging-debian:tag"),
        ("rpm", "xrpld", "ghcr.io/xrplf/xrpld/packaging-rhel:tag"),
    ]
    # There is no packaging image for any other distro.
    assert packaging({"ubuntu": [plain]}) is None


def test_images_name_the_distro() -> None:
    def accepted(build: str, package: str) -> bool:
        try:
            g.LinuxImages(build=build, package=package)
        except AssertionError:
            return False
        return True

    assert accepted(IMAGES.build, IMAGES.package)
    assert not accepted("ghcr.io/xrplf/xrpld/nix-ubuntu:tag", IMAGES.package)
    assert not accepted(IMAGES.build, "ghcr.io/xrplf/xrpld/packaging-debian:tag")


def test_packaged_sanitizer_config_builds_for_the_installed_files() -> None:
    sanitized = {
        "compiler": ["clang"],
        "events": [g.Event.PUSH],
        "sanitizers": ["address"],
    }
    assert rejected(package={}, **sanitized, **WITH_VALIDATOR_KEYS)
    assert not rejected(
        package={},
        **sanitized,
        extra_cmake_args=f"{g.VALIDATOR_KEYS_ARG} {g.SANITIZER_DIR_ARG}",
    )
    assert not rejected(**sanitized)


def test_sanitizer_build_packages_as_its_own_variant() -> None:
    sanitized = {
        "compiler": ["clang"],
        "events": [g.Event.TAG],
        "sanitizers": ["address", "thread"],
        "extra_cmake_args": f"{g.VALIDATOR_KEYS_ARG} {g.SANITIZER_DIR_ARG}",
    }
    assert rejected(package={"variant": "asan"}, **sanitized)
    assert rejected(package={}, **{**sanitized, "compiler": ["gcc", "clang"]})
    assert rejected(sanitizers=["bogus"])
    linux = g.LinuxFile(
        image=IMAGES,
        configs={"debian": [linux_config(package={}, **sanitized)]},
    )
    entries = g.expand_linux_packaging(linux, g.Event.TAG)
    assert [e.package_name for e in entries] == [
        "xrpld-clang-release-asan",
        "xrpld-clang-release-tsan",
    ]
    # The install test reads the sanitizer of a package from this list.
    assert g.packages_by_type(entries) == {
        "deb": [
            {"package_name": "xrpld-clang-release-asan", "sanitizer": "asan"},
            {"package_name": "xrpld-clang-release-tsan", "sanitizer": "tsan"},
        ],
        "rpm": [],
    }


def test_clang_only_sanitizer_is_checked() -> None:
    for sanitizer in g.CLANG_ONLY_SANITIZERS:
        assert rejected(sanitizers=[sanitizer])
        assert rejected(sanitizers=[sanitizer], compiler=["gcc", "clang"])
        assert not rejected(sanitizers=[sanitizer], compiler=["clang"])
        # A disabled config is checked too.
        assert rejected(sanitizers=[sanitizer], disabled="a reason")


def test_package_names_are_unique_per_format() -> None:
    asan = {"compiler": ["clang"], "build_type": ["Release"], "sanitizers": ["address"]}
    # The asserts and the suffix are not in a sanitizer package's name.
    packaged = f"{g.VALIDATOR_KEYS_ARG} {g.SANITIZER_DIR_ARG}"
    asserted = linux_config(
        package={}, extra_cmake_args=f"{packaged} -Dassert=ON", **asan
    )
    unasserted = linux_config(
        package={}, suffix="plain", extra_cmake_args=packaged, **asan
    )
    assert packaging({"debian": [asserted, unasserted]}) is None
    assert packaging({"debian": [asserted], "rhel": [unasserted]}) is not None


def test_build_pkg_accepts_every_generated_variant() -> None:
    build_pkg = load_build_pkg()
    assert g.BASE_NAME == build_pkg.BASE_NAME
    assert g.SANITIZER_DIR_ARG == build_pkg.SANITIZER_DIR_ARG
    assert {
        g.sanitizer_variant(compiler, "Release", sanitizer)
        for compiler in ("gcc", "clang")
        for sanitizer in g._SANITIZER_SUFFIX
        # No variant exists for a sanitizer that gcc does not implement.
        if sanitizer not in g.CLANG_ONLY_SANITIZERS
    } == set(build_pkg.SANITIZER_VARIANTS)
    for event in EVENTS:
        for entry in g.expand_linux_packaging(LINUX, event):
            assert entry.package_variant in build_pkg.VARIANTS, (event, entry)


def test_install_test_finds_the_debug_symbols_of_a_sanitizer_package() -> None:
    # The install test downloads '*-<sanitizer>-pkg-debug', which must match
    # only the artifact of its package.
    assert (
        "name: ${{ matrix.xrpld_artifact_name }}-pkg-debug"
        in PACKAGE_WORKFLOW.read_text()
    )
    install = INSTALL_WORKFLOW.read_text()
    assert 'pattern: "*-${{ matrix.package.sanitizer }}-pkg-debug"' in install
    sanitizer_variants = load_build_pkg().SANITIZER_VARIANTS
    checked = set()
    for event in EVENTS:
        entries = g.expand_linux_packaging(LINUX, event)
        for entry in entries:
            # Only a sanitizer package states a sanitizer.
            is_sanitizer_variant = entry.package_variant in sanitizer_variants
            assert bool(entry.sanitizer) == is_sanitizer_variant, (event, entry)
            if not entry.sanitizer:
                continue
            matched = [
                e
                for e in entries
                if e.xrpld_artifact_name.endswith(f"-{entry.sanitizer}")
            ]
            assert matched == [entry], (event, entry)
            checked.add(entry.sanitizer)
    assert checked == {name.lower() for name in sanitizer_variants.values()}


def suppression_matches(template: str, text: str) -> bool:
    """Tell if a sanitizer applies a suppression template to a text.

    The template matches a part of the text. A '*' stands for any characters,
    a '^' at the start for the start of the text and a '$' at the end for its
    end.

    @param template The template of a suppression.
    @param text The text that the sanitizer compares it with.
    @return True if the template matches the text.
    """
    pattern = ".*".join(re.escape(part) for part in template.strip("^$").split("*"))
    if template.startswith("^"):
        pattern = "^" + pattern
    if template.endswith("$"):
        pattern += "$"
    return re.search(pattern, text) is not None


def macros_around(source: str, wanted: str) -> list[str] | None:
    """List the macros of the '#ifdef' blocks that enclose a line of a source text.

    @param source The source text.
    @param wanted The line to find.
    @return The macros, outermost first, or None if the text does not have the line.
    """
    macros: list[str] = []
    for line in source.splitlines():
        if line == wanted:
            return macros
        if line.startswith("#ifdef "):
            macros.append(line.split()[1])
        elif line.startswith("#endif"):
            macros.pop()
    return None


def test_install_test_names_the_self_test_of_a_sanitizer_build() -> None:
    # No compiled-in suppression may hide the function or the file that the
    # install test looks for in the report of 'xrpld --sanitizer'.
    install = INSTALL_WORKFLOW.read_text()
    assert "xrpld --sanitizer " in install
    assert re.search(r'\(\s*"sanitizer",', MAIN_SOURCE.read_text())
    path = re.search(r"^\s*source_file=(\S+)$", install, re.MULTILINE)
    assert path
    assert (SRC_DIR / path.group(1)).is_file(), path.group(1)
    source = (SRC_DIR / path.group(1)).read_text()
    build_pkg = load_build_pkg()
    assert f'"{build_pkg.SANITIZER_DIR}/${{packaged}}"' in install

    cases = re.findall(
        r"^\s*(\w+)\)\s+function=(\w+) type=[\w-]+ variable=(\w+) packaged=(\S+)",
        install,
        re.MULTILINE,
    )
    # The package keys its files by the name of the case in capitals.
    assert {case[0].upper() for case in cases} == set(build_pkg.SANITIZER_SUPPRESSIONS)
    # A sanitizer sees the source file with its absolute path.
    names = [path.group(1), str(SRC_DIR / path.group(1)), "runSanitizerSelfTest"]
    for sanitizer, function, variable, packaged in cases:
        shipped = build_pkg.SANITIZER_SUPPRESSIONS[sanitizer.upper()]
        assert shipped.get(variable) == packaged, (sanitizer, variable, packaged)
        macros = macros_around(source, f"{function}()")
        assert macros == ["SANITIZERS", f"XRPL_{sanitizer.upper()}"], function
        names.append(function)

    for file in sorted(SUPPRESSIONS_DIR.glob("*.supp")):
        for line in file.read_text().splitlines():
            if not line.strip() or line.startswith("#"):
                continue
            template = line.partition(":")[2].strip()
            for name in names:
                assert not suppression_matches(template, name), (file.name, line)
    ignorelist = (SUPPRESSIONS_DIR / "sanitizer-ignorelist.txt").read_text()
    for template in re.findall(r"^\w+:(\S+)", ignorelist, re.MULTILINE):
        for name in names:
            assert not suppression_matches(f"^{template}$", name), template


def test_disabled_config_is_built_by_no_event() -> None:
    disabled = linux_config(events=list(g.Event), disabled="a reason")
    linux = g.LinuxFile(image=IMAGES, configs={"ubuntu": [disabled]})
    platform = g.PlatformFile(
        platform="macos/arm64",
        runner=[],
        configs=[g.PlatformConfig(build_type=["Release"], events=list(g.Event))],
    )
    platform.configs[0].disabled = "a reason"
    for event in g.Event:
        assert not g.expand_linux_matrix(linux, event), event
        assert not g.expand_platform_matrix(platform, event), event


def test_disabled_config_is_still_checked() -> None:
    assert rejected(events=[], disabled="a reason")
    assert rejected(disabled=True)
    assert rejected(disabled="")
    assert rejected(disabled="  ")
    assert not rejected(disabled=None)


def test_disabled_config_is_named_by_its_entries() -> None:
    linux = linux_config(compiler=["gcc", "clang"], disabled="a reason")
    assert g.entry_names("ubuntu", linux) == [
        "ubuntu-gcc-release-amd64",
        "ubuntu-clang-release-amd64",
    ]
    platform = g.PlatformConfig(
        build_type=["Release"], events=[g.Event.PUSH], toolchain="nix"
    )
    platform.disabled = "a reason"
    assert g.entry_names("macos/arm64", platform) == ["macos-arm64-release-nix"]


# --- invariants over the JSON files -------------------------------------------


def test_config_names_are_unique() -> None:
    for event in EVENTS:
        names = build_names(event)
        assert len(names) == len(set(names)), event


def test_dispatch_and_one_schedule_build_every_config() -> None:
    for cfg in (c for c in CONFIGS if not c.disabled):
        assert g.Event.WORKFLOW_DISPATCH in cfg.events, cfg
        scheduled = {g.Event.SCHEDULE, g.Event.WEEKLY} & set(cfg.events)
        assert len(scheduled) == 1, cfg


def test_weekly_builds_linux_only_and_packages_nothing() -> None:
    # The weekly workflow has a Linux build job and no package job.
    for pf in PLATFORMS:
        assert not g.expand_platform_matrix(pf, g.Event.WEEKLY), pf.platform
    assert g.expand_linux_matrix(LINUX, g.Event.WEEKLY)
    assert not g.expand_linux_packaging(LINUX, g.Event.WEEKLY)


def test_pull_request_builds_part_of_what_the_merge_events_build() -> None:
    assert set(build_names(g.Event.PULL_REQUEST)) <= set(
        build_names(g.Event.MERGE_GROUP)
    )


def sanitizer_config(sanitizer: str, distro: str = "ubuntu") -> g.LinuxConfig:
    """Find the one config of 'distro' that lists 'sanitizer'."""
    found = [c for c in LINUX.configs[distro] if sanitizer in c.sanitizers]
    assert len(found) == 1, (sanitizer, distro, found)
    return found[0]


def test_msan_config_names() -> None:
    assert g.entry_names("ubuntu", sanitizer_config("memory")) == [
        "ubuntu-clang-debug-amd64-msan",
        "ubuntu-clang-release-amd64-msan",
    ]


def test_msan_builds_where_the_clang_asan_package_builds_but_the_tag() -> None:
    # A tag builds only packaged configs, and the MSan configs are not packaged.
    asan = sanitizer_config("address", "debian")
    assert set(sanitizer_config("memory").events) == set(asan.events) - {
        g.Event.TAG_SANITIZERS
    }


def test_merge_events_build_the_same_matrix() -> None:
    def packages(event: g.Event) -> list[g.PackagingEntry]:
        # Only a push publishes, so that field is left out of the comparison.
        entries = g.expand_linux_packaging(LINUX, event)
        return [dataclasses.replace(e, publish=False) for e in entries]

    for event in MERGE_EVENTS:
        assert set(build_names(event)) == set(build_names(g.Event.MERGE_GROUP)), event
        assert packages(event) == packages(g.Event.MERGE_GROUP), event


def test_each_package_is_published_by_a_push_or_by_the_nightly_run() -> None:
    def names(event: g.Event) -> set[str]:
        return {e.package_name for e in packaged(event)}

    # A push publishes all that it packages, and the nightly run the rest.
    assert published(g.Event.PUSH) == names(g.Event.PUSH)
    assert published(g.Event.SCHEDULE) == names(g.Event.SCHEDULE) - names(g.Event.PUSH)
    publishing = (g.Event.PUSH, g.Event.SCHEDULE, *TAG_EVENTS)
    for event in EVENTS:
        assert names(event) <= names(g.Event.SCHEDULE), event
        if event not in publishing:
            assert not published(event), event


def test_tag_builds_only_what_it_publishes() -> None:
    entries = packaged(g.Event.TAG)
    assert all(e.publish for e in entries)
    names = {e.xrpld_artifact_name.removeprefix("xrpld-") for e in entries}
    assert set(build_names(g.Event.TAG)) == names | downloaded_by_name()


def test_tag_builds_and_packages_no_sanitizer_config() -> None:
    # A sanitizer build is slow and can fail, so it is not in the release chain.
    matrix = g.expand_linux_matrix(LINUX, g.Event.TAG)
    assert matrix
    assert not [e.config_name for e in matrix if e.sanitizers]
    assert not [e.package_name for e in packaged(g.Event.TAG) if e.sanitizer]


def test_tag_sanitizers_builds_and_publishes_the_packaged_sanitizer_configs() -> None:
    # The nightly run packages every package, so it names every sanitizer package.
    sanitizer = [e for e in packaged(g.Event.SCHEDULE) if e.sanitizer]
    assert sanitizer
    entries = packaged(g.Event.TAG_SANITIZERS)
    assert entries == [dataclasses.replace(e, publish=True) for e in sanitizer]
    assert set(build_names(g.Event.TAG_SANITIZERS)) == {
        e.xrpld_artifact_name.removeprefix("xrpld-") for e in entries
    }


def test_tag_chains_share_no_artifact_and_no_package() -> None:
    # Both chains are in one run, so they share its artifacts: a config in both
    # would upload one artifact twice, and a package in both would be published
    # twice and could be installed in place of the other.
    release, sanitizers = TAG_EVENTS
    assert not set(build_names(release)) & set(build_names(sanitizers))
    names = [
        {(e.package_type, e.package_name) for e in packaged(event)}
        for event in TAG_EVENTS
    ]
    assert not names[0] & names[1]


def test_tag_chains_publish_what_develop_publishes() -> None:
    develop = published(g.Event.PUSH) | published(g.Event.SCHEDULE)
    assert develop
    assert published(g.Event.TAG) | published(g.Event.TAG_SANITIZERS) == develop


def test_packaging_consumes_what_the_same_event_builds() -> None:
    for event in EVENTS:
        built = set(build_names(event))
        for entry in g.expand_linux_packaging(LINUX, event):
            assert entry.xrpld_artifact_name.removeprefix("xrpld-") in built, event
            assert (
                entry.validator_keys_artifact_name.removeprefix("validator-keys-")
                in built
            ), event
            assert entry.package_type in g.PACKAGE_TYPES.values()


def test_docker_job_runs_for_the_plain_deb_and_finds_its_downloads() -> None:
    # The Docker job copies only the plain xrpld deb into its image context, so
    # it runs only in a call that packages that deb. It downloads the artifacts
    # below whether or not their config is disabled, so disabling one of them
    # needs a workflow change as well.
    condition = (
        "if: ${{ contains(fromJson(needs.generate-matrix.outputs.deb_packages)"
        f".*.package_name, '{g.BASE_NAME}') }}}}"
    )
    assert condition in PACKAGE_WORKFLOW.read_text()
    for event in EVENTS:
        if packages_plain_deb(event):
            assert downloaded_by_name() <= set(build_names(event)), event
        elif packaged(event):
            assert event == g.Event.TAG_SANITIZERS, event
    assert packages_plain_deb(g.Event.TAG)


def test_install_test_of_a_format_without_a_package_is_skipped() -> None:
    # GitHub Actions fails a job whose strategy matrix has no entries, and the
    # sanitizer chain of a tag has no RPM.
    workflow = PACKAGE_WORKFLOW.read_text()
    for package_type in g.PACKAGE_TYPES.values():
        output = f"needs.generate-matrix.outputs.{package_type}_packages"
        assert f"if: ${{{{ {output} != '[]' }}}}" in workflow, package_type
        assert f"packages: ${{{{ {output} }}}}" in workflow, package_type
    assert json.dumps(g.packages_by_type([])["rpm"]) == "[]"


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
