#!/usr/bin/env python3
"""Build an RPM or Debian package from the pre-built xrpld and validator-keys binaries.

The build tool for the chosen format has to be on PATH, so this runs in the
vanilla distro image that matches it.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import textwrap
from datetime import UTC, datetime
from pathlib import Path

# This script lives in the repository it packages.
SRC_DIR = Path(__file__).resolve().parents[1]

PRE_RELEASE = re.compile(r"^(b|rc)(0|[1-9][0-9]*)$")

# Channels a tag of any version is published to, rather than only bN/rcN.
ANY_VERSION_CHANNELS = ("custom", "private")

# The version of any untagged build, which is all the develop channel publishes.
DEV_VERSION = "0.0.0-dev"

# Channels an untagged build is packaged for: develop, or none for a local build.
DEV_VERSION_CHANNELS = ("develop", "UNRELEASED")

# The package name a variant suffixes, and the name every variant keeps for its
# on-disk paths (/usr/bin/xrpld, /etc/xrpld, xrpld.service).
BASE_NAME = "xrpld"

# The flavours that can be built, '' being the plain xrpld package. A variant
# needs a config in linux.json to be built by CI; see package/README.md.
# The build metadata that the binary of a sanitizer build reports, as
# cmake/XrplSanitizers.cmake names it, keyed by the last part of its variant.
SANITIZER_METADATA = {"asan": "ASAN", "ubsan": "UBSAN", "tsan": "TSAN"}

# A sanitizer variant names the compiler, the build type and the sanitizer of
# its build, such as clang-release-asan.
SANITIZER_VARIANTS = tuple(
    f"{compiler}-{build_type}-{sanitizer}"
    for compiler in ("gcc", "clang")
    for build_type in ("debug", "release")
    for sanitizer in SANITIZER_METADATA
)

VARIANTS = ("", "assert", *SANITIZER_VARIANTS)

# The runtime options of each sanitizer, keyed like SANITIZER_METADATA: the
# environment variable that carries them, and the option file and suppression
# file in sanitizers/suppressions that it names. These are the files that CI
# runs the tests with (reusable-build-test-config.yml). An ASan build runs
# LeakSanitizer too.
SANITIZER_OPTIONS = {
    "asan": (
        ("ASAN_OPTIONS", "runtime-asan-options.txt", "asan.supp"),
        ("LSAN_OPTIONS", "runtime-lsan-options.txt", "lsan.supp"),
    ),
    "ubsan": (("UBSAN_OPTIONS", "runtime-ubsan-options.txt", "ubsan.supp"),),
    "tsan": (("TSAN_OPTIONS", "runtime-tsan-options.txt", "tsan.supp"),),
}

# Where a sanitizer package installs those files, and the drop-in that makes
# xrpld.service read them. debian/rules installs both under the same names.
SANITIZER_DIR = f"/usr/share/{BASE_NAME}/sanitizers"
SANITIZER_DROP_IN = "10-sanitizer.conf"

# Files both packaging systems consume, staged under the same names.
STAGED_FROM_BUILD = ("xrpld", "validator-keys", "validator-keys-LICENSE")
STAGED_FROM_SRC = {
    "cfg/xrpld-example.cfg": "xrpld.cfg",
    "cfg/validators-example.txt": "validators.txt",
    "LICENSE.md": "LICENSE.md",
    "README.md": "README.md",
}
STAGED_UNITS = ("xrpld.service", "xrpld.sysusers", "xrpld.tmpfiles", "xrpld.logrotate")

# debian/ files debhelper keys by package name, staged as '<package>.<name>'.
DEBIAN_PKG_FILES = ("docs", "links")

# Debian control files have no conditionals, so what makes a variant replace the
# plain package is rendered into control.in rather than written there.
DEB_VARIANT_FIELDS = """\
Conflicts: xrpld
Replaces: xrpld
Provides: xrpld (= ${binary:Version})"""

TOKEN = re.compile(r"@[A-Z_]+@")


def run(*command: object, cwd: Path | None = None) -> None:
    """Echo a command and run it."""
    argv = [str(part) for part in command]
    print("+ " + " ".join(argv), flush=True)
    subprocess.run(argv, check=True, cwd=cwd)


def capture(*command: object) -> str:
    """Run a command and return its stdout, stripped."""
    argv = [str(part) for part in command]
    # stderr is left alone so a failing command explains itself.
    return subprocess.run(
        argv, stdout=subprocess.PIPE, text=True, check=True
    ).stdout.strip()


def package_version(reported: str, channel: str) -> str:
    """Normalise a reported version into one the package formats accept.

    - Release: unchanged (3.2.0 -> 3.2.0).
    - bN/rcN pre-release: '-' becomes '~', to sort before the release
      (3.2.0-b1 -> 3.2.0~b1).
    - custom, private: any version, '-' inside the pre-release and build
      metadata becomes '.' (3.4.0-custom-1 -> 3.4.0~custom.1).
    - develop, UNRELEASED: 0.0.0-dev without build metadata, so builds sort by
      package release, not commit hash (0.0.0-dev+abc1234 -> 0.0.0~dev).
      develop accepts nothing else.
    """
    # Metadata first, as it may contain '-' too.
    release, plus, metadata = reported.partition("+")
    if release == DEV_VERSION and channel in DEV_VERSION_CHANNELS:
        return DEV_VERSION.replace("-", "~")
    assert channel != "develop", (
        f"unsupported version {reported!r}: "
        f"the develop channel only accepts {DEV_VERSION}."
    )
    base, _, pre_release = release.partition("-")
    if channel in ANY_VERSION_CHANNELS:
        pre_release = pre_release.replace("-", ".")
        metadata = metadata.replace("-", ".")
    version = (f"{base}~{pre_release}" if pre_release else base) + plus + metadata

    # BuildInfo already SemVer-validates the version. Packaging adds one narrower
    # constraint: after normalisation the version must not contain '-', because
    # RPM forbids it in Version and Debian reads it as the revision separator.
    assert "-" not in version, (
        f"unsupported version {reported!r}: {version!r} cannot contain '-'. "
        "Use a single-token pre-release like 3.2.0-b1 or 3.2.0-rc2."
    )
    if channel in ANY_VERSION_CHANNELS:
        return version
    assert pre_release or not plus, (
        f"unsupported version {reported!r}: "
        "build metadata is only supported on bN/rcN pre-releases."
    )
    assert not pre_release or PRE_RELEASE.match(pre_release), (
        f"unsupported pre-release {pre_release!r}: use bN or rcN, "
        "e.g. 3.2.0-b1 or 3.2.0-rc2."
    )
    return version


def render(template: Path, dest: Path, values: dict[str, str]) -> None:
    """Write template to dest with its @TOKEN@ placeholders substituted.

    A token left without a value fails the build rather than reaching dpkg.
    """
    text = template.read_text()
    for token, value in values.items():
        text = text.replace(f"@{token}@", value)

    missing = sorted(set(TOKEN.findall(text)))
    assert not missing, f"{template}: no value for {', '.join(missing)}"

    # An empty value at the end of a stanza would otherwise leave a blank line,
    # which is what ends a stanza.
    dest.write_text(text.rstrip("\n") + "\n")


def package_name(variant: str) -> str:
    """The binary package name for a variant: '' -> xrpld, 'assert' -> xrpld-assert."""
    return f"{BASE_NAME}-{variant}" if variant else BASE_NAME


def read_version(xrpld: Path) -> str:
    """Read the version from the binary that is about to be packaged."""
    fields = capture(xrpld, "--version").partition("\n")[0].split()
    assert len(fields) >= 3, f"cannot read a version from {xrpld} --version"
    return fields[2]


def without_sanitizer_metadata(reported: str, variant: str) -> str:
    """Remove the name of the sanitizer that a sanitizer build appends to the
    build metadata of its version. The metadata of a tag stays.

    A release channel rejects the sanitizer's metadata, and the name of the
    variant carries it already.
    """
    name = SANITIZER_METADATA[variant.rpartition("-")[2]]
    if reported.endswith(f".{name}"):
        return reported.removesuffix(f".{name}")
    return reported.removesuffix(f"+{name}")


def sanitizer_drop_in(variant: str) -> str:
    """Render the systemd drop-in of a sanitizer variant.

    It sets each environment variable of the variant's sanitizer to the option
    file and the suppression file that the package installs, so the service
    runs with the options that CI tests with.
    """
    lines = [
        "# The runtime options of this sanitizer build. To change one, set the",
        "# same variable in a drop-in of your own under",
        f"# /etc/systemd/system/{BASE_NAME}.service.d, with a name that sorts later.",
        "[Service]",
    ]
    for variable, options, suppressions in SANITIZER_OPTIONS[
        variant.rpartition("-")[2]
    ]:
        value = (
            f"include={SANITIZER_DIR}/{options}:"
            f"suppressions={SANITIZER_DIR}/{suppressions}"
        )
        lines.append(f"Environment={variable}={value}")
    return "\n".join(lines) + "\n"


def stage_sanitizer_options(dest: Path, variant: str) -> None:
    """Stage what makes the service of a sanitizer variant run with its options.

    The option and suppression files of the variant's sanitizer go into
    dest/sanitizers, and the drop-in that names them is written beside it.
    """
    staged = dest / "sanitizers"
    staged.mkdir(parents=True, exist_ok=True)
    source = SRC_DIR / "sanitizers" / "suppressions"
    for _, options, suppressions in SANITIZER_OPTIONS[variant.rpartition("-")[2]]:
        for name in (options, suppressions):
            shutil.copy2(source / name, staged / name)
    (dest / SANITIZER_DROP_IN).write_text(sanitizer_drop_in(variant))


def check_binaries(build_dir: Path) -> None:
    """Fail unless the binaries and their notices are present and runnable."""
    missing = [
        name
        for name in ("xrpld", "validator-keys")
        if not os.access(build_dir / name, os.X_OK)
    ]
    assert not missing, (
        f"missing or not executable in {build_dir}: {' '.join(missing)}. "
        "Both binaries come from a single CMake build directory configured with "
        "-Dxrpld=ON -Dvalidator_keys=ON."
    )

    # No package goes out without the attribution.
    notice = build_dir / "validator-keys-LICENSE"
    assert notice.is_file(), (
        f"missing {notice}. cmake/XrplValidatorKeys.cmake copies it out of the "
        "fetched validator-keys-tool source, so reconfigure with -Dvalidator_keys=ON."
    )

    # Catches a binary still pointing at the Nix store's ELF loader, since
    # packaging runs in a vanilla distro container.
    capture(build_dir / "validator-keys", "--version")


def source_date_epoch() -> int:
    """The last commit's timestamp."""
    # git refuses to read a checkout owned by another user, which is what a CI
    # container or a bind mount hands it.
    return int(
        capture(
            "git",
            "-c",
            f"safe.directory={SRC_DIR}",
            "-C",
            SRC_DIR,
            "log",
            "-1",
            "--format=%ct",
        )
    )


def stage_common(build_dir: Path, dest: Path) -> None:
    """Copy everything both packaging systems consume into dest."""
    dest.mkdir(parents=True, exist_ok=True)

    for name in STAGED_FROM_BUILD:
        shutil.copy2(build_dir / name, dest / name)
    for source, name in STAGED_FROM_SRC.items():
        shutil.copy2(SRC_DIR / source, dest / name)


def stage_units(dest: Path, *, prefix: str = "") -> None:
    """Copy the systemd, sysusers, tmpfiles and logrotate files into dest.

    Each format wants them somewhere else: rpmbuild reads them from SOURCES by
    path, debhelper from debian/ by package name -- hence 'prefix', which makes
    the copies 'xrpld-assert.xrpld.service' and so on.
    """
    for name in STAGED_UNITS:
        shutil.copy2(SRC_DIR / "package" / "shared" / name, dest / f"{prefix}{name}")


def build_rpm(build_dir: Path, *, version: str, pkg_release: str, variant: str) -> None:
    """Stage the spec and its sources, then build the binary RPMs."""
    topdir = build_dir / "rpmbuild"
    for name in ("BUILD", "BUILDROOT", "RPMS", "SOURCES", "SPECS", "SRPMS"):
        (topdir / name).mkdir(parents=True, exist_ok=True)

    spec = topdir / "SPECS" / "xrpld.spec"
    shutil.copy2(SRC_DIR / "package" / "rpm" / "xrpld.spec", spec)
    stage_common(build_dir, topdir / "SOURCES")
    stage_units(topdir / "SOURCES")

    # The spec defaults it to nothing, so a plain build is unchanged.
    variant_defines = ["--define", f"pkg_variant {variant}"] if variant else []

    run(
        "rpmbuild",
        "-bb",
        "--define",
        f"_topdir {topdir}",
        "--define",
        f"pkg_version {version}",
        "--define",
        f"pkg_release {pkg_release}",
        # The image tracks the newest distro, but the packages target el9.
        "--define",
        "dist .el9",
        *variant_defines,
        spec,
    )


def stage_debian(dest: Path, name: str) -> None:
    """Stage the debian directory for the package name being built."""
    source = SRC_DIR / "package" / "debian"
    shutil.copytree(
        source, dest, ignore=shutil.ignore_patterns("*.in", *DEBIAN_PKG_FILES)
    )

    values = {
        "PKG": name,
        "VARIANT_FIELDS": "" if name == BASE_NAME else DEB_VARIANT_FIELDS,
    }
    render(source / "control.in", dest / "control", values)
    render(source / "lintian-overrides.in", dest / f"{name}.lintian-overrides", values)

    for suffix in DEBIAN_PKG_FILES:
        shutil.copy2(source / suffix, dest / f"{name}.{suffix}")


def build_deb(
    build_dir: Path,
    *,
    version: str,
    reported: str,
    pkg_release: str,
    channel: str,
    epoch: int,
    name: str,
    variant: str,
) -> None:
    """Stage the debian directory and its sources, then build the binary DEBs."""
    staging = build_dir / "debbuild" / "source"
    stage_common(build_dir, staging)
    stage_debian(staging / "debian", name)
    if variant in SANITIZER_VARIANTS:
        stage_sanitizer_options(staging, variant)

    # Prefixed whether it is a variant's name or not: debian/rules names them
    # explicitly either way.
    stage_units(staging / "debian", prefix=f"{name}.")

    date = datetime.fromtimestamp(epoch, UTC).strftime("%a, %d %b %Y %H:%M:%S %z")
    # The leading spaces are significant to dpkg.
    changelog = textwrap.dedent(f"""\
        {name} ({version}-{pkg_release}) {channel}; urgency=medium
          * Release {reported}.

         -- XRPL Foundation <contact@xrplf.org>  {date}
        """)
    (staging / "debian" / "changelog").write_text(changelog)

    run("dpkg-buildpackage", "-b", "--no-sign", "-d", cwd=staging)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--package-type",
        required=True,
        choices=("deb", "rpm"),
        help="the package format to build",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=Path("build"),
        help="directory holding the xrpld and validator-keys binaries (default: %(default)s)",
    )
    parser.add_argument(
        "--pkg-release",
        default="1",
        help="package release iteration (default: %(default)s)",
    )
    parser.add_argument(
        "--variant",
        default="",
        choices=VARIANTS,
        help="the flavour of the package to build: a variant <VARIANT> produces "
        "xrpld-<VARIANT>, which ships the same paths as xrpld and replaces it "
        "(default: the plain xrpld package)",
    )
    parser.add_argument(
        "--channel",
        required=True,
        choices=("stable", "rc", "beta", "custom", "develop", "private", "UNRELEASED"),
        help="release channel, written to debian/changelog",
    )
    args = parser.parse_args()
    package_type: str = args.package_type
    build_dir: Path = args.build_dir.resolve()
    pkg_release: str = args.pkg_release
    channel: str = args.channel
    variant: str = args.variant
    name = package_name(variant)

    assert build_dir.is_dir(), (
        f"build directory not found: {build_dir}. Build the binaries before "
        "packaging, or point --build-dir at the directory holding them."
    )

    # The spec does not install the runtime options of a sanitizer, and no
    # sanitizer build is packaged as an RPM.
    assert package_type == "deb" or variant not in SANITIZER_VARIANTS, (
        f"the {variant} variant can only be packaged as a DEB: "
        "xrpld.spec does not install the runtime options of a sanitizer."
    )

    check_binaries(build_dir)
    reported = read_version(build_dir / "xrpld")
    # Only the package version drops the sanitizer's metadata: the changelog
    # still records the version the binary reports.
    version = package_version(
        (
            without_sanitizer_metadata(reported, variant)
            if variant in SANITIZER_VARIANTS
            else reported
        ),
        channel,
    )
    epoch = source_date_epoch()

    # rpmbuild and dpkg-buildpackage both honour this for file timestamps.
    os.environ["SOURCE_DATE_EPOCH"] = str(epoch)

    # Remove both build trees, because a package left from an earlier build would
    # otherwise be picked up and published alongside this one.
    for tree in ("debbuild", "rpmbuild"):
        shutil.rmtree(build_dir / tree, ignore_errors=True)

    print(f"Building {package_type} {name} {version}-{pkg_release}", flush=True)

    if package_type == "deb":
        build_deb(
            build_dir,
            version=version,
            reported=reported,
            pkg_release=pkg_release,
            channel=channel,
            epoch=epoch,
            name=name,
            variant=variant,
        )
    else:
        build_rpm(build_dir, version=version, pkg_release=pkg_release, variant=variant)


if __name__ == "__main__":
    main()
