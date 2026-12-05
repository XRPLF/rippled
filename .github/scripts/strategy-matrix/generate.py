#!/usr/bin/env python3
import argparse
import dataclasses
import itertools
import json
import re
import sys
from collections.abc import Sequence
from enum import StrEnum
from pathlib import Path

THIS_DIR = Path(__file__).parent.resolve()

# The platforms a matrix is generated for, each read from its own JSON file.
LINUX = "linux"
MACOS = "macos"
WINDOWS = "windows"
PLATFORMS = (LINUX, MACOS, WINDOWS)

# The architectures a Linux config can list.
AMD64 = "amd64"
ARM64 = "arm64"


def config_file(platform: str) -> Path:
    """Locate the JSON file a platform's configs are read from."""
    return THIS_DIR / f"{platform}.json"


_BASE_CMAKE_ARGS = [
    "-Dtests=ON",
    "-Dwerr=ON",
    "-Dxrpld=ON",
    "-Dwextra=ON",
    "-Drust=ON",
]

VALIDATOR_KEYS_ARG = "-Dvalidator_keys=ON"

# The package format that the configs of each packaged distro build, each with
# its own install-test job in reusable-package.yml.
PACKAGE_TYPES = {"debian": "deb", "rhel": "rpm"}

# The package name a variant suffixes, as build_pkg.py's BASE_NAME spells it:
# the two have to agree, or the artifact globs miss what was built.
BASE_NAME = "xrpld"

# The sanitizer whose builds need a C++ standard library instrumented with it.
# Its configs build in an MSan image: a plain nix image plus that library, as
# nix/docker/msan.Dockerfile builds it.
MEMORY_SANITIZER = "memory"

# Maps sanitizer names (as used in cmake) to short config-name suffixes.
_SANITIZER_SUFFIX: dict[str, str] = {
    "address": "asan",
    "undefinedbehavior": "ubsan",
    "thread": "tsan",
    MEMORY_SANITIZER: "msan",
}

# The sanitizers whose builds can be packaged. build_pkg.py and
# cmake/XrplPackaging.cmake name no MemorySanitizer variant, so an MSan build
# is only built and tested.
PACKAGED_SANITIZERS = tuple(s for s in _SANITIZER_SUFFIX if s != MEMORY_SANITIZER)

# The tag the image workflows give the images of a commit, as Docker's metadata
# action spells it: this prefix and the first characters of the commit hash.
IMAGE_TAG_PREFIX = "sha-"
IMAGE_TAG_HASH_LENGTH = 7


def _split_tag(image: str) -> tuple[str, str]:
    """Split an image reference into its repository and its tag, which is empty
    when it has none. A colon before the last slash is a registry port."""
    repository, colon, tag = image.rpartition(":")
    if not colon or "/" in tag:
        return image, ""
    return repository, tag


def tag_of(image: str) -> str:
    """The tag of an image reference, or empty if it has none."""
    return _split_tag(image)[1]


def with_tag(image: str, tag: str) -> str:
    """'image' with 'tag' in place of its own tag."""
    return f"{_split_tag(image)[0]}:{tag}"


def msan_image(image: str) -> str:
    """The MSan image of the plain nix image 'image': its repository gets the
    MemorySanitizer suffix, so nix-<distro> becomes nix-<distro>-msan, and the
    tag stays."""
    repository, tag = _split_tag(image)
    name = f"{repository}-{_SANITIZER_SUFFIX[MEMORY_SANITIZER]}"
    return f"{name}:{tag}" if tag else name


def image_tag_of_commit(commit: str) -> str:
    """The tag of the images the image workflows build for 'commit'."""
    assert re.fullmatch(r"[0-9a-f]{40}", commit), f"not a commit hash: {commit!r}."
    return IMAGE_TAG_PREFIX + commit[:IMAGE_TAG_HASH_LENGTH]


def commit_of_image_tag(image_tag: str) -> str:
    """The start of the hash of the commit whose images carry 'image_tag'."""
    pattern = rf"{IMAGE_TAG_PREFIX}([0-9a-f]{{{IMAGE_TAG_HASH_LENGTH},40}})"
    match = re.fullmatch(pattern, image_tag)
    assert match, f"image tag {image_tag!r} does not name a commit."
    return match.group(1)


def config_name(
    distro: str,
    compiler: str,
    build_type: str,
    arch: str,
    suffix: str = "",
    sanitizer: str = "",
) -> str:
    """Name a config. Its artifacts are named after it, so packaging reuses this."""
    parts = [s for s in [suffix, _SANITIZER_SUFFIX.get(sanitizer, "")] if s]
    return "-".join([f"{distro}-{compiler}-{build_type.lower()}-{arch}", *parts])


def sanitizer_variant(compiler: str, build_type: str, sanitizer: str) -> str:
    """Name the package variant of a sanitizer build, as XrplPackaging.cmake does."""
    return f"{compiler}-{build_type.lower()}-{_SANITIZER_SUFFIX[sanitizer]}"


def get_cmake_args(build_type: str, extra_args: str) -> str:
    """Get the full list of CMake arguments for a config."""
    args = _BASE_CMAKE_ARGS.copy()
    if extra_args:
        args.extend(extra_args.split())
    return " ".join(args)


class Event(StrEnum):
    """The matrix events."""

    # The GitHub events that reach reusable-strategy-matrix.yml.
    PULL_REQUEST = "pull_request"
    MERGE_GROUP = "merge_group"
    PUSH = "push"
    SCHEDULE = "schedule"
    WORKFLOW_DISPATCH = "workflow_dispatch"
    # The events derived from context: a labeled pull request and the push of a tag.
    READY_TO_MERGE = "ready_to_merge"
    TAG = "tag"


class RefType(StrEnum):
    """What github.ref_type can be."""

    BRANCH = "branch"
    TAG = "tag"


GITHUB_EVENTS = (
    Event.PULL_REQUEST,
    Event.MERGE_GROUP,
    Event.PUSH,
    Event.SCHEDULE,
    Event.WORKFLOW_DISPATCH,
)

# The labels that select READY_TO_MERGE and MERGE_GROUP on a pull request.
READY_TO_MERGE_LABEL = "Ready to merge"
MERGE_GROUP_LABEL = "Merge CI"


def matrix_event(event: Event, labels: list[str], ref_type: RefType) -> Event:
    """Resolve a GitHub event, the pull request's labels and the ref type to a
    matrix event.

    If a pull request has both labels, "Merge CI" wins.
    """
    if event == Event.PULL_REQUEST:
        if MERGE_GROUP_LABEL in labels:
            return Event.MERGE_GROUP
        if READY_TO_MERGE_LABEL in labels:
            return Event.READY_TO_MERGE
    if event == Event.PUSH and ref_type == RefType.TAG:
        return Event.TAG
    return event


def _read_events(events: Sequence[str]) -> list[Event]:
    """Check a config's 'events' list and convert it to Event members."""
    assert events and all(
        e in Event for e in events
    ), f"unsupported events {events!r}: list one or more of {', '.join(Event)}."
    return [Event(e) for e in events]


def _check_disabled(disabled: object) -> None:
    """Check that a config's 'disabled' field, when present, is a reason."""
    assert disabled is None or (
        isinstance(disabled, str) and disabled.strip()
    ), f"'disabled' takes the reason the config is disabled, not {disabled!r}."


# ---------------------------------------------------------------------------
# Input types — shapes of the JSON config files
# ---------------------------------------------------------------------------


# Every config lists in 'events' the matrix events that build it, drawn from
# Event. No event implies another. Every config lists 'schedule' and
# 'workflow_dispatch', so the nightly run and a manual run build every config.
#
# Configs may also opt into 'benchmark' to smoke-run the benchmarks, or carry a
# 'package' map to be packaged as well. Either applies to every entry a config
# expands into. Each entry of a packaged config must build a package name of
# its own, which the generator checks.
#
# A config with a 'disabled' reason is built by no event until the field is
# removed. The reason says why, since JSON has no comments. Its other fields
# are still checked, so it can be enabled again by deleting that one line.


@dataclasses.dataclass
class PackageConfig:
    """The 'package' map of a config whose binaries are also packaged."""

    # A flavour of the package, named xrpld-<variant>, for a config whose
    # binaries are not the plain release build. A variant can exist as a DEB
    # only or as an RPM only. A config with a sanitizer leaves it empty,
    # because the compiler, the build type and the sanitizer of an entry name
    # its variant.
    variant: str = ""
    # If false, the publish job only lists the uploads it would make, on every
    # event. Such a config cannot list 'tag', which builds only what it
    # publishes.
    publish: bool = True


@dataclasses.dataclass
class LinuxConfig:
    """One entry in a linux.json 'configs' array."""

    compiler: list[str]
    build_type: list[str]
    arch: list[str]
    events: list[Event]
    benchmark: bool = False  # If true, smoke-run the benchmarks after testing.
    sanitizers: list[str] = dataclasses.field(default_factory=list)
    suffix: str = ""
    extra_cmake_args: str = ""
    package: PackageConfig | None = None  # Set to also package this config.
    disabled: str | None = None  # Reason why no event builds this config.

    def sanitizer_entries(self) -> list[str]:
        """The sanitizer of each entry the config expands into: one per listed
        sanitizer, or a single entry without one, which the empty string marks.
        """
        return self.sanitizers or [""]

    def __post_init__(self) -> None:
        _check_disabled(self.disabled)
        assert all(s in _SANITIZER_SUFFIX for s in self.sanitizers), (
            f"unsupported sanitizers {self.sanitizers!r}: "
            f"use one or more of {', '.join(_SANITIZER_SUFFIX)}."
        )
        self.events = _read_events(self.events)
        if isinstance(self.package, dict):
            self.package = PackageConfig(**self.package)
        if self.package is None:
            return
        assert (
            "Debug" not in self.build_type
        ), "a config with a 'package' map cannot list the Debug build type."
        assert MEMORY_SANITIZER not in self.sanitizers, (
            f"a config with a 'package' map cannot list {MEMORY_SANITIZER!r}: "
            f"no package variant builds it."
        )
        assert not (self.sanitizers and self.package.variant), (
            f"a config with a sanitizer gets its package variant from its "
            f"compiler, build type and sanitizer; remove {self.package.variant!r}."
        )
        assert VALIDATOR_KEYS_ARG in self.extra_cmake_args.split(), (
            f"a config with a 'package' map must pass {VALIDATOR_KEYS_ARG}; "
            f"got {self.extra_cmake_args!r}."
        )
        assert (
            self.package.publish or Event.TAG not in self.events
        ), "a config whose package is not published cannot list 'tag'."


@dataclasses.dataclass
class LinuxImages:
    """The 'image' map of linux.json, with '{distro}' standing for the distro."""

    build: str  # The nix image that the configs build in.
    package: str  # The image that packages them.

    def __post_init__(self) -> None:
        for image in (self.build, self.package):
            assert "{distro}" in image, f"image {image!r} does not name a {{distro}}."


@dataclasses.dataclass
class LinuxFile:
    """Shape of linux.json."""

    image: LinuxImages
    configs: dict[str, list[LinuxConfig]]  # Maps each distro to its configs.

    @classmethod
    def load(cls, path: Path) -> "LinuxFile":
        data = json.loads(path.read_text())
        return cls(
            image=LinuxImages(**data["image"]),
            configs={
                distro: [LinuxConfig(**c) for c in cfgs]
                for distro, cfgs in data["configs"].items()
            },
        )

    def __post_init__(self) -> None:
        for distro, configs in self.configs.items():
            assert distro in PACKAGE_TYPES or all(c.package is None for c in configs), (
                f"cannot package {distro}: only {', '.join(PACKAGE_TYPES)} configs "
                f"have a packaging image."
            )


@dataclasses.dataclass
class PlatformConfig:
    """One entry in macos.json's or windows.json's 'configs' array."""

    build_type: list[str]
    events: list[Event]
    build_only: bool = False  # If true, skip tests (e.g. macOS/Windows Debug).
    benchmark: bool = False  # If true, smoke-run the benchmarks after testing.
    extra_cmake_args: str = ""
    # "" is the runner's system compiler, "nix" the flake's CI environment.
    # macOS only: Linux always builds in a Nix image, Windows has no Nix.
    toolchain: str = ""
    disabled: str | None = None  # Reason why no event builds this config.

    def __post_init__(self) -> None:
        _check_disabled(self.disabled)
        if isinstance(self.build_type, str):
            self.build_type = [self.build_type]
        self.events = _read_events(self.events)


@dataclasses.dataclass
class PlatformFile:
    """Shape of macos.json and windows.json."""

    platform: str  # For example "macos/arm64" or "windows/amd64".
    runner: list[str]  # GitHub Actions runner labels.
    configs: list[PlatformConfig]

    @classmethod
    def load(cls, path: Path) -> "PlatformFile":
        data = json.loads(path.read_text())
        return cls(
            platform=data["platform"],
            runner=data["runner"],
            configs=[PlatformConfig(**c) for c in data["configs"]],
        )


# ---------------------------------------------------------------------------
# Output types — shapes of the generated GitHub Actions matrix entries
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class Architecture:
    platform: str
    runner: list[str]


@dataclasses.dataclass
class MatrixEntry:
    """One entry in the generated build/test strategy matrix."""

    config_name: str
    cmake_args: str
    cmake_target: str
    build_only: bool
    benchmark: bool
    build_type: str
    architecture: Architecture
    sanitizers: str
    image: str = ""  # Container image; empty for macOS/Windows (runs natively).
    compiler: str = ""  # Compiler name ("gcc" or "clang"); empty for macOS/Windows.
    toolchain: str = ""  # "nix" for the flake's CI environment; see PlatformConfig.


@dataclasses.dataclass
class PackagingEntry:
    """One entry in the generated packaging strategy matrix."""

    xrpld_artifact_name: str
    validator_keys_artifact_name: str
    image: str
    package_type: str  # A value of PACKAGE_TYPES; drives the format-specific steps.
    package_variant: str  # Passed to build_pkg.py --variant; empty for xrpld.
    package_name: str  # The name it builds under, which the artifact globs use.
    publish: bool  # If false, the publish job is a dry run on every event.


@dataclasses.dataclass
class MsanImageEntry:
    """One entry in the generated MSan image matrix: an image and an arch."""

    distro: str
    arch: str
    platform: str  # The Docker platform, for example "linux/amd64".
    runner: str  # The GitHub-hosted runner the image is built on.
    base_image: str  # The plain nix image it adds the instrumented libc++ to.
    image: str  # Its multi-arch tag.
    arch_image: str  # Its tag for this arch alone, merged into 'image'.


# ---------------------------------------------------------------------------
# Matrix expansion
# ---------------------------------------------------------------------------

_ARCHS: dict[str, Architecture] = {
    AMD64: Architecture(
        platform="linux/amd64", runner=["self-hosted", "Linux", "X64", "heavy"]
    ),
    ARM64: Architecture(
        platform="linux/arm64",
        runner=["self-hosted", "Linux", "ARM64", "heavy-arm64"],
    ),
}


# The GitHub-hosted runners an image is built on, by arch, as in XRPLF/actions'
# build-multiarch-image.yml.
_IMAGE_RUNNERS: dict[str, str] = {AMD64: "ubuntu-latest", ARM64: "ubuntu-24.04-arm"}

# The MSan image a forced build makes when no enabled config names one: the
# distro and arch linux.json's MemorySanitizer configs build on.
MSAN_DEFAULT_IMAGE = ("ubuntu", AMD64)


def build_image(linux: LinuxFile, distro: str, sanitizer: str = "") -> str:
    """The image a config of 'distro' with 'sanitizer' builds in: linux.json's
    build image, or its MSan image for the MemorySanitizer."""
    image = linux.image.build.replace("{distro}", distro)
    return msan_image(image) if sanitizer == MEMORY_SANITIZER else image


def expand_linux_matrix(linux: LinuxFile, event: Event) -> list[MatrixEntry]:
    """Expand a LinuxFile into the flat matrix 'event' builds.

    Each config entry is expanded over the cross-product of its compiler,
    build_type, sanitizers, and architecture lists. A config is included when
    its 'events' list contains 'event'.
    """
    entries: list[MatrixEntry] = []

    for distro, configs in linux.configs.items():
        for cfg in configs:
            if cfg.disabled or event not in cfg.events:
                continue
            effective_archs = {arch: _ARCHS[arch] for arch in cfg.arch}

            for compiler, build_type, sanitizer, (arch, arch_info) in itertools.product(
                cfg.compiler,
                cfg.build_type,
                cfg.sanitizer_entries(),
                effective_archs.items(),
            ):
                name = config_name(
                    distro, compiler, build_type, arch, cfg.suffix, sanitizer
                )
                entries.append(
                    MatrixEntry(
                        config_name=name,
                        image=build_image(linux, distro, sanitizer),
                        cmake_args=get_cmake_args(build_type, cfg.extra_cmake_args),
                        cmake_target="all",
                        build_only=False,
                        benchmark=cfg.benchmark,
                        build_type=build_type,
                        architecture=arch_info,
                        sanitizers=sanitizer,
                        compiler=compiler,
                    )
                )

    return entries


def expand_linux_packaging(linux: LinuxFile, event: Event) -> list[PackagingEntry]:
    """Generate the packaging matrix from the configs that carry a 'package' map
    and list 'event'.

    Packaging consumes the binaries that config's build job uploaded, so the
    artifact names come from the same config name, sanitizer included.

    Packaging itself runs in vanilla distro images (debian:trixie, almalinux:10)
    instead of the nix-based build images, because deb/rpm tooling (debhelper,
    rpm-build) is taken from the distro's archive rather than from nixpkgs.

    Two entries of one package type must not build the same package name. The
    install-test and publish jobs download every package into one directory,
    so one package would silently replace the other.

    @param linux The parsed linux.json.
    @param event The event to generate the packaging matrix for.
    @return One entry per package that 'event' builds.
    """
    entries = []
    # The artifact of the config that builds each (type, name), to name both
    # configs of a collision.
    built_by: dict[tuple[str, str], str] = {}
    for distro, configs in linux.configs.items():
        for cfg in configs:
            if cfg.disabled or cfg.package is None or event not in cfg.events:
                continue
            for compiler, build_type, sanitizer, arch in itertools.product(
                cfg.compiler, cfg.build_type, cfg.sanitizer_entries(), cfg.arch
            ):
                # The packaging workflow hardcodes an amd64 runner.
                assert arch == AMD64, f"cannot package {distro} on {arch}"
                name = config_name(
                    distro, compiler, build_type, arch, cfg.suffix, sanitizer
                )
                variant = (
                    sanitizer_variant(compiler, build_type, sanitizer)
                    if sanitizer
                    else cfg.package.variant
                )
                entry = PackagingEntry(
                    xrpld_artifact_name=f"xrpld-{name}",
                    validator_keys_artifact_name=f"validator-keys-{name}",
                    image=linux.image.package.replace("{distro}", distro),
                    package_type=PACKAGE_TYPES[distro],
                    package_variant=variant,
                    package_name=f"{BASE_NAME}-{variant}" if variant else BASE_NAME,
                    publish=cfg.package.publish,
                )
                key = (entry.package_type, entry.package_name)
                assert key not in built_by, (
                    f"{built_by.get(key)} and {entry.xrpld_artifact_name} both "
                    f"build the {entry.package_type} package {entry.package_name}"
                )
                built_by[key] = entry.xrpld_artifact_name
                entries.append(entry)

    return entries


def expand_msan_images(
    linux: LinuxFile, image_tag: str, force: bool = False
) -> list[MsanImageEntry]:
    """The MSan images the enabled MemorySanitizer configs build in, one per
    distro and arch, on linux.json's build images tagged 'image_tag'.

    Every config lists an event, so some event builds every config that is not
    disabled. With no such config there are no images, which pauses them. With
    'force', MSAN_DEFAULT_IMAGE takes their place.
    """
    targets = sorted(
        {
            (distro, arch)
            for distro, configs in linux.configs.items()
            for cfg in configs
            if not cfg.disabled and MEMORY_SANITIZER in cfg.sanitizers
            for arch in cfg.arch
        }
    )
    if force and not targets:
        targets = [MSAN_DEFAULT_IMAGE]
    entries = []
    for distro, arch in targets:
        base_image = with_tag(linux.image.build.replace("{distro}", distro), image_tag)
        image = msan_image(base_image)
        entries.append(
            MsanImageEntry(
                distro=distro,
                arch=arch,
                platform=_ARCHS[arch].platform,
                runner=_IMAGE_RUNNERS[arch],
                base_image=base_image,
                image=image,
                arch_image=f"{image}-{arch}",
            )
        )
    return entries


def package_names_by_type(entries: list[PackagingEntry]) -> dict[str, list[str]]:
    """The names of the packages in 'entries', keyed by format.

    Derived from the packaging matrix rather than listed again, so the packages
    the install-test jobs look for are the packages that were built.
    """
    return {
        package_type: sorted(
            {e.package_name for e in entries if e.package_type == package_type}
        )
        for package_type in PACKAGE_TYPES.values()
    }


def expand_platform_matrix(pf: PlatformFile, event: Event) -> list[MatrixEntry]:
    """Expand a PlatformFile (macOS or Windows) into the matrix 'event' builds.

    A config is included when its 'events' list contains 'event'.
    """
    platform_name, arch = pf.platform.split("/")
    is_windows = platform_name == WINDOWS

    entries: list[MatrixEntry] = []
    for cfg in pf.configs:
        if cfg.disabled or event not in cfg.events:
            continue
        for build_type in cfg.build_type:
            name = f"{platform_name}-{arch}-{build_type.lower()}"
            if cfg.toolchain:
                name += f"-{cfg.toolchain}"
            entries.append(
                MatrixEntry(
                    config_name=name,
                    cmake_args=get_cmake_args(build_type, cfg.extra_cmake_args),
                    cmake_target="install" if is_windows else "all",
                    build_only=cfg.build_only,
                    benchmark=cfg.benchmark,
                    build_type=build_type,
                    architecture=Architecture(platform=pf.platform, runner=pf.runner),
                    sanitizers="",
                    toolchain=cfg.toolchain,
                )
            )
    return entries


def entry_names(where: str, cfg: LinuxConfig | PlatformConfig) -> list[str]:
    """Name the matrix entries a config expands into, whether or not it is
    disabled, so a disabled one is reported under the job names CI shows. The
    config is found under 'where': the distro of a Linux config, or the platform
    of another one.
    """
    enabled = dataclasses.replace(cfg, disabled=None)
    entries: list[MatrixEntry]
    if isinstance(enabled, LinuxConfig):
        images = LinuxImages(build="{distro}", package="{distro}")
        linux = LinuxFile(image=images, configs={where: [enabled]})
        entries = expand_linux_matrix(linux, enabled.events[0])
    else:
        pf = PlatformFile(platform=where, runner=[], configs=[enabled])
        entries = expand_platform_matrix(pf, enabled.events[0])
    return [e.config_name for e in entries]


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="Generate a CI strategy matrix for all platforms or a specific one."
    )
    parser.add_argument(
        "-c",
        "--config",
        help="Platform to generate for ('linux', 'macos', or 'windows'). Defaults to all platforms.",
        choices=PLATFORMS,
        default=None,
    )
    parser.add_argument(
        "-p",
        "--packaging",
        help="Emit the Linux packaging matrix instead of the build/test matrix.",
        action="store_true",
    )
    parser.add_argument(
        "--msan-images",
        help="Emit the matrix of the MSan images the enabled configs build in, "
        "instead of the build/test matrix. Needs no --event or --ref-type.",
        action="store_true",
    )
    msan_base = parser.add_mutually_exclusive_group()
    msan_base.add_argument(
        "--image-tag",
        help="With --msan-images: the tag of the plain images to build on. "
        "Defaults to the tag of linux.json's build image.",
    )
    msan_base.add_argument(
        "--commit",
        help="With --msan-images: build on the plain images of this commit hash.",
    )
    parser.add_argument(
        "--force",
        help="With --msan-images: emit the default MSan image when no enabled "
        "config names one.",
        action="store_true",
    )
    parser.add_argument(
        "--event",
        help="The GitHub event that triggered the run (github.event_name).",
        type=Event,
        choices=GITHUB_EVENTS,
    )
    parser.add_argument(
        "--labels",
        help="The pull request's label names as a JSON array "
        "(github.event.pull_request.labels.*.name). Empty means none.",
        default="",
    )
    parser.add_argument(
        "--ref-type",
        help="The type of the ref the run is for (github.ref_type).",
        type=RefType,
        choices=list(RefType),
    )
    args = parser.parse_args()

    if args.msan_images:
        linux = LinuxFile.load(config_file(LINUX))
        if args.commit:
            image_tag = image_tag_of_commit(args.commit)
        else:
            image_tag = args.image_tag or tag_of(linux.image.build)
        msan_images = expand_msan_images(linux, image_tag, args.force)
        print(f"image_tag={image_tag}")
        # The image workflow builds from the commit the tag names.
        print(f"commit={commit_of_image_tag(image_tag)}")
        # GitHub Actions fails a job whose strategy matrix has no entries, so
        # the build job reads this count and skips on zero.
        print(f"count={len(msan_images)}")
        include = [dataclasses.asdict(e) for e in msan_images]
        print(f"matrix={json.dumps({'include': include})}")
        sys.exit(0)
    if args.event is None or args.ref_type is None:
        parser.error("--event and --ref-type are required without --msan-images.")

    labels = json.loads(args.labels) if args.labels else []
    event = matrix_event(args.event, labels, args.ref_type)

    entries: list[MatrixEntry] | list[PackagingEntry]
    if args.packaging:
        entries = expand_linux_packaging(LinuxFile.load(config_file(LINUX)), event)
        # One list per format, so each install-test job installs the packages its
        # own format produced.
        for package_type, names in package_names_by_type(entries).items():
            print(f"{package_type}_package_names={json.dumps(names)}")
        # An unlabeled pull request packages nothing, and GitHub Actions fails a
        # job whose strategy matrix has no entries, so the package job reads this
        # count and skips on zero.
        print(f"count={len(entries)}")
    else:
        matrix: list[MatrixEntry] = []
        configs: list[tuple[str, LinuxConfig | PlatformConfig]] = []
        if args.config in (LINUX, None):
            linux = LinuxFile.load(config_file(LINUX))
            matrix += expand_linux_matrix(linux, event)
            configs += [(d, c) for d, cfgs in linux.configs.items() for c in cfgs]
        for platform in (MACOS, WINDOWS):
            if args.config in (platform, None):
                pf = PlatformFile.load(config_file(platform))
                matrix += expand_platform_matrix(pf, event)
                configs += [(pf.platform, c) for c in pf.configs]
        # Every event builds something, and GitHub Actions fails a job whose
        # strategy matrix has no entries.
        where = f"{args.config} config" if args.config else "config"
        assert matrix, f"no {where} builds on '{event}'."
        entries = matrix
        # Standard output goes to ${GITHUB_OUTPUT}, so the annotations go to
        # standard error, where the runner reads workflow commands as well.
        for where, cfg in configs:
            if cfg.disabled:
                print(
                    "::warning title=Disabled CI config::"
                    f"{', '.join(entry_names(where, cfg))}: {cfg.disabled}",
                    file=sys.stderr,
                )

    print(f"matrix={json.dumps({'include': [dataclasses.asdict(e) for e in entries]})}")
