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
import itertools
import re
import sys
from types import ModuleType
from typing import Any

import generate as g

LINUX = g.LinuxFile.load(g.config_file(g.LINUX))
PLATFORMS = [g.PlatformFile.load(g.config_file(p)) for p in (g.MACOS, g.WINDOWS)]
EVENTS = tuple(g.Event)
MERGE_EVENTS = (g.Event.READY_TO_MERGE, g.Event.MERGE_GROUP, g.Event.PUSH)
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
INSTALL_TEST = SRC_DIR / "package" / "test_sanitizer_install.sh"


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
    """Generate the packaging matrix of linux.json for an event.

    @param event The event.
    @return The entries of the matrix.
    """
    return g.expand_linux_packaging(LINUX, event)


def published(event: g.Event) -> set[str]:
    """Name the packages of linux.json that an event can publish.

    @param event The event.
    @return The names of the packages.
    """
    return {e.package_name for e in packaged(event) if e.publish}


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
    install={"deb": ["debian:tag"], "rpm": ["rhel:tag"]},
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
    assert (
        event(g.Event.PULL_REQUEST, [g.FULL_CI_LABEL], g.RefType.BRANCH)
        == g.Event.WORKFLOW_DISPATCH
    )
    both = [g.READY_TO_MERGE_LABEL, g.MERGE_GROUP_LABEL]
    assert event(g.Event.PULL_REQUEST, both, g.RefType.BRANCH) == g.Event.MERGE_GROUP
    assert (
        event(g.Event.PULL_REQUEST, both[::-1], g.RefType.BRANCH) == g.Event.MERGE_GROUP
    )
    every = [g.READY_TO_MERGE_LABEL, g.FULL_CI_LABEL, g.MERGE_GROUP_LABEL]
    assert (
        event(g.Event.PULL_REQUEST, every, g.RefType.BRANCH)
        == g.Event.WORKFLOW_DISPATCH
    )


def test_other_events_ignore_labels() -> None:
    for event in g.GITHUB_EVENTS:
        if event != g.Event.PULL_REQUEST:
            for label in (g.MERGE_GROUP_LABEL, g.FULL_CI_LABEL):
                assert g.matrix_event(event, [label], g.RefType.BRANCH) == event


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


def test_sanitizer_build_packages_as_its_own_variant() -> None:
    sanitized = {
        "compiler": ["gcc", "clang"],
        "events": [g.Event.TAG],
        "sanitizers": ["address", "thread"],
        **WITH_VALIDATOR_KEYS,
    }
    assert rejected(package={"variant": "asan"}, **sanitized)
    assert rejected(sanitizers=["bogus"])
    linux = g.LinuxFile(
        image=IMAGES,
        configs={"debian": [linux_config(package={}, **sanitized)]},
    )
    entries = g.expand_linux_packaging(linux, g.Event.TAG)
    assert [e.package_name for e in entries] == [
        "xrpld-gcc-release-asan",
        "xrpld-gcc-release-tsan",
        "xrpld-clang-release-asan",
        "xrpld-clang-release-tsan",
    ]
    # The install test reads the sanitizer and the artifact of a package from
    # this matrix.
    assert g.install_matrix(linux, entries) == [
        {
            "package_type": "deb",
            "package": {
                "package_name": f"xrpld-{compiler}-release-{sanitizer}",
                "sanitizer": sanitizer,
                "xrpld_artifact_name": f"xrpld-debian-{compiler}-release-amd64-{sanitizer}",
            },
            "image": "debian:tag",
        }
        for compiler in ("clang", "gcc")
        for sanitizer in ("asan", "tsan")
    ]


def test_install_matrix_has_each_package_in_every_image_of_its_format() -> None:
    package = linux_config(package={}, **WITH_VALIDATOR_KEYS)
    configs = {"debian": [package], "rhel": [package]}

    def installs(install: dict[str, list[str]]) -> list[tuple[object, object]]:
        linux = g.LinuxFile(
            image=dataclasses.replace(IMAGES, install=install), configs=configs
        )
        entries = g.expand_linux_packaging(linux, g.Event.PUSH)
        return [
            (i["package_type"], i["image"]) for i in g.install_matrix(linux, entries)
        ]

    assert installs({"deb": ["debian:old", "debian:new"], "rpm": ["rhel:tag"]}) == [
        ("deb", "debian:old"),
        ("deb", "debian:new"),
        ("rpm", "rhel:tag"),
    ]
    # A format that no image installs would get no install test.
    for install in ({"deb": ["debian:tag"]}, {"deb": ["debian:tag"], "rpm": []}):
        try:
            installs(install)
        except AssertionError:
            continue
        raise AssertionError(f"{install} is accepted.")


def test_each_packaged_format_of_linux_json_has_install_images() -> None:
    # install_matrix() rejects a format that has a package and no image.
    for event in EVENTS:
        g.install_matrix(LINUX, packaged(event))


def test_package_names_are_unique_per_format() -> None:
    asan = {"compiler": ["clang"], "build_type": ["Release"], "sanitizers": ["address"]}
    # The asserts and the suffix are not in a sanitizer package's name.
    asserted = linux_config(
        package={}, extra_cmake_args=f"{g.VALIDATOR_KEYS_ARG} -Dassert=ON", **asan
    )
    unasserted = linux_config(package={}, suffix="plain", **WITH_VALIDATOR_KEYS, **asan)
    assert packaging({"debian": [asserted, unasserted]}) is None
    assert packaging({"debian": [asserted], "rhel": [unasserted]}) is not None


def test_build_pkg_accepts_every_generated_variant() -> None:
    build_pkg = load_build_pkg()
    assert g.BASE_NAME == build_pkg.BASE_NAME
    assert {
        g.sanitizer_variant(compiler, "Release", sanitizer)
        for compiler in ("gcc", "clang")
        for sanitizer in g._SANITIZER_SUFFIX
    } == set(build_pkg.SANITIZER_VARIANTS)
    for event in EVENTS:
        for entry in packaged(event):
            assert entry.package_variant in build_pkg.VARIANTS, (event, entry)
            # build_pkg.py packages a sanitizer build only as a DEB.
            assert not entry.sanitizer or entry.package_type == "deb", (event, entry)


def test_install_test_finds_the_package_and_its_sanitizer() -> None:
    # The install test downloads the artifact that the package job uploads.
    assert (
        "name: ${{ matrix.xrpld_artifact_name }}-pkg\n" in PACKAGE_WORKFLOW.read_text()
    )
    assert (
        "name: ${{ matrix.package.xrpld_artifact_name }}-pkg\n"
        in INSTALL_WORKFLOW.read_text()
    )
    sanitizer_variants = load_build_pkg().SANITIZER_VARIANTS
    checked = set()
    for event in EVENTS:
        for entry in g.expand_linux_packaging(LINUX, event):
            is_sanitizer_variant = entry.package_variant in sanitizer_variants
            assert bool(entry.sanitizer) == is_sanitizer_variant, (event, entry)
            checked.add(entry.sanitizer)
    assert checked == {"", *(name.lower() for name in sanitizer_variants.values())}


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


def test_no_suppression_hides_the_self_test_of_a_sanitizer_build() -> None:
    install = INSTALL_TEST.read_text()
    path = re.search(r"^source_file=(\S+)$", install, re.MULTILINE)
    assert path
    source = (SRC_DIR / path.group(1)).read_text()
    functions = re.findall(r"\bfunction=(\w+)", install)
    assert functions
    for function in functions:
        assert f"\n{function}()\n" in source, function
    # A sanitizer sees the source file with its absolute path, and a function
    # with its namespace.
    names = [
        path.group(1),
        str(SRC_DIR / path.group(1)),
        "runSanitizerSelfTest",
        *functions,
        "xrpl::runSanitizerSelfTest()",
        *(f"xrpl::(anonymous namespace)::{function}()" for function in functions),
    ]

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
    disabled = linux_config(
        events=list(g.Event), disabled="a reason", package={}, **WITH_VALIDATOR_KEYS
    )
    linux = g.LinuxFile(image=IMAGES, configs={"debian": [disabled]})
    platform = g.PlatformFile(
        platform="macos/arm64",
        runner=[],
        configs=[g.PlatformConfig(build_type=["Release"], events=list(g.Event))],
    )
    platform.configs[0].disabled = "a reason"
    for event in g.Event:
        assert not g.expand_linux_matrix(linux, event), event
        # A package job has no artifact to download without the build job.
        assert not g.expand_linux_packaging(linux, event), event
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


def test_scheduled_events_build_and_package_every_sanitizer() -> None:
    entries = [
        e
        for event in (g.Event.SCHEDULE, g.Event.WEEKLY)
        for e in g.expand_linux_matrix(LINUX, event)
    ]
    built = {(e.compiler, e.build_type, e.sanitizers) for e in entries}
    compilers = {e.compiler for e in entries}
    build_types = {e.build_type for e in entries}
    packages = {e.sanitizer for e in packaged(g.Event.SCHEDULE)}
    variants = load_build_pkg().SANITIZER_VARIANTS
    for sanitizer, suffix in g._SANITIZER_SUFFIX.items():
        assert suffix in packages, sanitizer
        for compiler, build_type in itertools.product(compilers, build_types):
            # build_pkg.py has a variant for each compiler that has the sanitizer.
            if g.sanitizer_variant(compiler, "Release", sanitizer) in variants:
                assert (compiler, build_type, sanitizer) in built, (
                    compiler,
                    build_type,
                    sanitizer,
                )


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


def test_merge_events_build_the_same_matrix() -> None:
    def packages(event: g.Event) -> list[g.PackagingEntry]:
        # Of the merge events, only a push publishes, so the comparison ignores
        # that field.
        return [dataclasses.replace(e, publish=False) for e in packaged(event)]

    for event in MERGE_EVENTS:
        assert set(build_names(event)) == set(build_names(g.Event.MERGE_GROUP)), event
        assert packages(event) == packages(g.Event.MERGE_GROUP), event


def test_each_package_is_published_by_a_push_or_by_the_nightly_run() -> None:
    def names(event: g.Event) -> set[str]:
        return {e.package_name for e in packaged(event)}

    assert published(g.Event.PUSH) == names(g.Event.PUSH)
    assert published(g.Event.SCHEDULE) == names(g.Event.SCHEDULE) - names(g.Event.PUSH)
    for event in EVENTS:
        assert names(event) <= names(g.Event.SCHEDULE), event
        if event not in (g.Event.PUSH, g.Event.TAG, g.Event.SCHEDULE):
            assert not published(event), event


def test_tag_builds_only_what_it_publishes() -> None:
    artifacts = {
        e.xrpld_artifact_name.removeprefix("xrpld-") for e in packaged(g.Event.TAG)
    }
    assert set(build_names(g.Event.TAG)) == artifacts | downloaded_by_name()


def test_packaging_consumes_what_the_same_event_builds() -> None:
    for event in EVENTS:
        built = set(build_names(event))
        for entry in packaged(event):
            assert entry.xrpld_artifact_name.removeprefix("xrpld-") in built, event
            assert (
                entry.validator_keys_artifact_name.removeprefix("validator-keys-")
                in built
            ), event
            assert entry.package_type in g.PACKAGE_TYPES.values()


def test_packaging_events_build_what_the_workflow_downloads() -> None:
    # The packaging workflow runs on every event that packages something, and
    # its Docker job downloads these artifacts whether or not their config is
    # disabled, so disabling one of them needs a workflow change as well.
    for event in EVENTS:
        if packaged(event):
            assert downloaded_by_name() <= set(build_names(event)), event


def test_packaging_events_build_a_plain_deb_and_every_format() -> None:
    # The Docker job has no condition and copies only the plain xrpld deb into
    # its image context, so every event that packages anything packages it.
    # Such an event also packages every format, so that no format can drop out
    # of a release without a failure here.
    for event in EVENTS:
        entries = packaged(event)
        if not entries:
            continue
        assert any(
            e.package_type == "deb" and not e.package_variant for e in entries
        ), event
        for package_type in g.PACKAGE_TYPES.values():
            assert any(e.package_type == package_type for e in entries), event


def test_tag_publishes_what_develop_publishes() -> None:
    develop = published(g.Event.PUSH) | published(g.Event.SCHEDULE)
    assert develop
    assert published(g.Event.TAG) == develop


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
