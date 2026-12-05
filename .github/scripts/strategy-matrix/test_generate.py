#!/usr/bin/env python3
"""
Tests for generate.py: the event rules, and invariants over the JSON files.

Run directly (no test framework needed):
    ./.github/scripts/strategy-matrix/test_generate.py
or under pytest:
    pytest .github/scripts/strategy-matrix/test_generate.py
"""

import importlib.util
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
BUILD_PKG = g.THIS_DIR.parents[2] / "package" / "build_pkg.py"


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
    unpublished = {"publish": False}
    assert not rejected(
        package=unpublished, events=[g.Event.PUSH], **WITH_VALIDATOR_KEYS
    )
    assert rejected(package=unpublished, events=[g.Event.TAG], **WITH_VALIDATOR_KEYS)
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
    assert [e.package_name for e in g.expand_linux_packaging(linux, g.Event.TAG)] == [
        "xrpld-gcc-release-asan",
        "xrpld-gcc-release-tsan",
        "xrpld-clang-release-asan",
        "xrpld-clang-release-tsan",
    ]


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
        for sanitizer in g.PACKAGED_SANITIZERS
    } == set(build_pkg.SANITIZER_VARIANTS)
    for event in EVENTS:
        for entry in g.expand_linux_packaging(LINUX, event):
            assert entry.package_variant in build_pkg.VARIANTS, (event, entry)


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


# --- MSan images --------------------------------------------------------------

MSAN_TAG = "sha-0123abc"
MSAN_IMAGES = g.LinuxImages(
    build=f"ghcr.io/xrplf/xrpld/nix-{{distro}}:{MSAN_TAG}", package=IMAGES.package
)


def msan_linux(*configs: g.LinuxConfig) -> g.LinuxFile:
    return g.LinuxFile(image=MSAN_IMAGES, configs={"ubuntu": list(configs)})


def msan_config(**overrides: Any) -> g.LinuxConfig:
    fields: dict[str, Any] = {
        "compiler": ["clang"],
        "sanitizers": [g.MEMORY_SANITIZER],
    }
    return linux_config(**{**fields, **overrides})


def test_memory_configs_build_in_the_msan_image() -> None:
    linux = msan_linux(
        msan_config(sanitizers=[g.MEMORY_SANITIZER, "undefinedbehavior"])
    )
    images = {e.sanitizers: e.image for e in g.expand_linux_matrix(linux, g.Event.PUSH)}
    assert images == {
        g.MEMORY_SANITIZER: f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{MSAN_TAG}",
        "undefinedbehavior": f"ghcr.io/xrplf/xrpld/nix-ubuntu:{MSAN_TAG}",
    }


def test_msan_images_are_those_of_enabled_memory_configs() -> None:
    linux = msan_linux(
        msan_config(arch=[g.AMD64, g.ARM64]),
        # The same distro and arch again: still one image per arch.
        msan_config(build_type=["Release"]),
        linux_config(sanitizers=["address"], arch=[g.ARM64]),
    )
    assert g.expand_msan_images(linux, MSAN_TAG) == [
        g.MsanImageEntry(
            distro="ubuntu",
            arch=g.AMD64,
            platform="linux/amd64",
            runner="ubuntu-latest",
            base_image=f"ghcr.io/xrplf/xrpld/nix-ubuntu:{MSAN_TAG}",
            image=f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{MSAN_TAG}",
            arch_image=f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{MSAN_TAG}-amd64",
        ),
        g.MsanImageEntry(
            distro="ubuntu",
            arch=g.ARM64,
            platform="linux/arm64",
            runner="ubuntu-24.04-arm",
            base_image=f"ghcr.io/xrplf/xrpld/nix-ubuntu:{MSAN_TAG}",
            image=f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{MSAN_TAG}",
            arch_image=f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{MSAN_TAG}-arm64",
        ),
    ]


def test_msan_images_take_the_tag_asked_for() -> None:
    # As for --commit or --image-tag: not the tag of linux.json's build image.
    other_tag = "sha-9999999"
    (entry,) = g.expand_msan_images(msan_linux(msan_config()), other_tag)
    assert entry.base_image == f"ghcr.io/xrplf/xrpld/nix-ubuntu:{other_tag}"
    assert entry.image == f"ghcr.io/xrplf/xrpld/nix-ubuntu-msan:{other_tag}"


def test_msan_images_pause_without_an_enabled_memory_config() -> None:
    paused = msan_linux(
        msan_config(disabled="a reason"), linux_config(sanitizers=["address"])
    )
    assert g.expand_msan_images(paused, MSAN_TAG) == []
    assert g.expand_msan_images(msan_linux(), MSAN_TAG) == []


def test_forced_msan_images_default_only_when_none_is_named() -> None:
    distro, arch = g.MSAN_DEFAULT_IMAGE
    forced = g.expand_msan_images(msan_linux(), MSAN_TAG, force=True)
    assert [(e.distro, e.arch) for e in forced] == [(distro, arch)]
    named = msan_linux(msan_config(arch=[g.ARM64]))
    forced = g.expand_msan_images(named, MSAN_TAG, force=True)
    assert [(e.distro, e.arch) for e in forced] == [("ubuntu", g.ARM64)]


def test_packaged_config_cannot_use_the_memory_sanitizer() -> None:
    package = {"package": {}, **WITH_VALIDATOR_KEYS}
    assert rejected(sanitizers=[g.MEMORY_SANITIZER], **package)
    assert not rejected(sanitizers=["address"], **package)
    assert not rejected(sanitizers=[g.MEMORY_SANITIZER])


def test_msan_image_names() -> None:
    assert (
        g.msan_image("ghcr.io/o/nix-ubuntu:sha-1") == "ghcr.io/o/nix-ubuntu-msan:sha-1"
    )
    # A colon before the last slash is a registry port, not a tag.
    assert g.msan_image("host:5000/nix-ubuntu") == "host:5000/nix-ubuntu-msan"
    assert g.with_tag("host:5000/nix:old", "new") == "host:5000/nix:new"
    assert g.tag_of("host:5000/nix") == ""
    assert g.tag_of("ghcr.io/o/nix:sha-1") == "sha-1"


def test_image_tags_name_commits() -> None:
    commit = "0123abcdef" * 4
    assert g.image_tag_of_commit(commit) == "sha-0123abc"
    assert g.commit_of_image_tag("sha-0123abc") == "0123abc"
    assert g.commit_of_image_tag(f"sha-{commit}") == commit
    for tag in ("latest", "sha-0123ab", "sha-0123abg", "0123abc", "sha-0123abc-amd64"):
        try:
            g.commit_of_image_tag(tag)
        except AssertionError:
            continue
        raise AssertionError(f"accepted {tag!r}")


# --- invariants over the JSON files -------------------------------------------


def test_image_tag_names_a_commit() -> None:
    # The MSan image workflow builds from the commit the tag names.
    assert g.commit_of_image_tag(g.tag_of(LINUX.image.build))


def test_config_names_are_unique() -> None:
    for event in EVENTS:
        names = build_names(event)
        assert len(names) == len(set(names)), event


def test_schedule_and_dispatch_build_every_config() -> None:
    for cfg in (c for c in CONFIGS if not c.disabled):
        assert g.Event.SCHEDULE in cfg.events, cfg
        assert g.Event.WORKFLOW_DISPATCH in cfg.events, cfg


def test_pull_request_builds_part_of_what_the_merge_events_build() -> None:
    assert set(build_names(g.Event.PULL_REQUEST)) <= set(
        build_names(g.Event.MERGE_GROUP)
    )


def test_merge_events_build_the_same_matrix() -> None:
    for event in MERGE_EVENTS:
        assert set(build_names(event)) == set(build_names(g.Event.MERGE_GROUP)), event
        assert g.expand_linux_packaging(LINUX, event) == g.expand_linux_packaging(
            LINUX, g.Event.MERGE_GROUP
        ), event


def test_tag_builds_only_what_it_publishes() -> None:
    entries = g.expand_linux_packaging(LINUX, g.Event.TAG)
    assert all(e.publish for e in entries)
    packaged = {e.xrpld_artifact_name.removeprefix("xrpld-") for e in entries}
    assert set(build_names(g.Event.TAG)) == packaged | downloaded_by_name()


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


def test_packaging_events_build_what_the_workflow_downloads() -> None:
    # The packaging workflow runs on every event that packages something, and
    # its Docker job downloads these artifacts whether or not their config is
    # disabled, so disabling one of them needs a workflow change as well.
    for event in EVENTS:
        if g.expand_linux_packaging(LINUX, event):
            assert downloaded_by_name() <= set(build_names(event)), event


def test_packaging_events_build_a_plain_deb_and_every_format() -> None:
    # The Docker job copies only the plain xrpld deb into its image context, and
    # the install-test job of a format fails on an empty package list, so every
    # event that packages anything packages the plain deb and at least one
    # package of every format.
    for event in EVENTS:
        entries = g.expand_linux_packaging(LINUX, event)
        if not entries:
            continue
        assert any(
            e.package_type == "deb" and not e.package_variant for e in entries
        ), event
        for package_type in g.PACKAGE_TYPES.values():
            assert any(e.package_type == package_type for e in entries), event


def test_tag_packages_what_push_publishes() -> None:
    tag = {e.package_name for e in g.expand_linux_packaging(LINUX, g.Event.TAG)}
    push = g.expand_linux_packaging(LINUX, g.Event.PUSH)
    assert tag
    assert tag == {e.package_name for e in push if e.publish}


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
