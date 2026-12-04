#!/usr/bin/env python3
"""
Tests for generate.py: the event rules, and invariants over the JSON files.

Run directly (no test framework needed):
    ./.github/scripts/strategy-matrix/test_generate.py
or under pytest:
    pytest .github/scripts/strategy-matrix/test_generate.py
"""

import re
import sys
from typing import Any

import generate as g

LINUX = g.LinuxFile.load(g.config_file(g.LINUX))
PLATFORMS = [g.PlatformFile.load(g.config_file(p)) for p in (g.MACOS, g.WINDOWS)]
EVENTS = tuple(g.Event)
CONFIGS = [c for cfgs in LINUX.configs.values() for c in cfgs] + [
    c for pf in PLATFORMS for c in pf.configs
]
PACKAGE_WORKFLOW = g.THIS_DIR.parents[1] / "workflows" / "reusable-package.yml"


def downloaded_by_name() -> set[str]:
    """Name the configs whose build artifact the packaging workflow downloads by
    a literal name, such as the voidstar binary for its Docker image, without
    the "xrpld-" artifact prefix.
    """
    pattern = r"^\s*name: xrpld-([a-z0-9-]+)\s*$"
    names = set(re.findall(pattern, PACKAGE_WORKFLOW.read_text(), re.MULTILINE))
    assert names
    return names


def build_names(event: g.Event) -> list[str]:
    entries = g.expand_linux_matrix(LINUX, event)
    for pf in PLATFORMS:
        entries += g.expand_platform_matrix(pf, event)
    return [e.config_name for e in entries]


def linux_config(**overrides: Any) -> g.LinuxConfig:
    fields: dict[str, Any] = {
        "compiler": ["gcc"],
        "build_type": ["Debug"],
        "arch": ["amd64"],
        "events": [g.Event.PUSH],
    }
    return g.LinuxConfig(**{**fields, **overrides})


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


def test_packaged_config_must_list_tag() -> None:
    package = {"type": g.PACKAGE_DEB, "image": "debian:trixie"}
    assert rejected(package=package, events=[g.Event.PUSH])
    assert not rejected(package=package, events=[g.Event.PUSH, g.Event.TAG])
    assert rejected(package={**package, "type": "msi"}, events=[g.Event.TAG])


def test_disabled_config_is_built_by_no_event() -> None:
    disabled = linux_config(events=list(g.Event), disabled="a reason")
    linux = g.LinuxFile(image_tag="tag", configs={"ubuntu": [disabled]})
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
        "ubuntu-gcc-debug-amd64",
        "ubuntu-clang-debug-amd64",
    ]
    platform = g.PlatformConfig(
        build_type=["Release"], events=[g.Event.PUSH], toolchain="nix"
    )
    platform.disabled = "a reason"
    assert g.entry_names("macos/arm64", platform) == ["macos-arm64-release-nix"]


# --- MSan images --------------------------------------------------------------

MSAN_TAG = "sha-0123abc"


def msan_linux(*configs: g.LinuxConfig) -> g.LinuxFile:
    return g.LinuxFile(image_tag=MSAN_TAG, configs={"ubuntu": list(configs)})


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
    assert g.commit_of_image_tag(LINUX.image_tag)


def test_config_names_are_unique() -> None:
    for event in EVENTS:
        names = build_names(event)
        assert len(names) == len(set(names)), event


def test_schedule_and_dispatch_build_every_config() -> None:
    for cfg in (c for c in CONFIGS if not c.disabled):
        assert g.Event.SCHEDULE in cfg.events, cfg
        assert g.Event.WORKFLOW_DISPATCH in cfg.events, cfg


def test_merge_queue_builds_what_ready_to_merge_builds() -> None:
    assert set(build_names(g.Event.READY_TO_MERGE)) <= set(
        build_names(g.Event.MERGE_GROUP)
    )


def test_packaging_consumes_what_the_same_event_builds() -> None:
    for event in EVENTS:
        built = set(build_names(event))
        for entry in g.expand_linux_packaging(LINUX, event):
            assert entry.xrpld_artifact_name.removeprefix("xrpld-") in built, event
            assert (
                entry.validator_keys_artifact_name.removeprefix("validator-keys-")
                in built
            ), event
            assert entry.package_type in g.PACKAGE_TYPES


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
            e.package_type == g.PACKAGE_DEB and not e.package_variant for e in entries
        ), event
        for package_type in g.PACKAGE_TYPES:
            assert any(e.package_type == package_type for e in entries), event


def test_tag_packages_every_packaged_config() -> None:
    tagged = g.expand_linux_packaging(LINUX, g.Event.TAG)
    assert tagged
    assert len(tagged) == len(
        g.expand_linux_packaging(LINUX, g.Event.WORKFLOW_DISPATCH)
    )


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
