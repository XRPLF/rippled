#!/usr/bin/env python3
"""Build an RPM or Debian package from the pre-built xrpld and validator-keys binaries.

The build tool for the chosen format has to be on PATH, so this runs in the
vanilla distro image that matches it.
"""

from __future__ import annotations

import argparse
import mmap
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

# A sanitizer variant names the compiler, the build type and the sanitizer of
# its build, such as clang-release-asan. Only a Release build is packaged.
# Each maps to the build metadata that its binary reports, as
# cmake/XrplSanitizers.cmake names it.
SANITIZER_VARIANTS = {
    f"{compiler}-release-{sanitizer}": sanitizer.upper()
    for compiler in ("gcc", "clang")
    for sanitizer in ("asan", "ubsan", "tsan")
}

# The flavours that can be built, '' being the plain xrpld package. A variant
# needs a config in linux.json to be built by CI. See package/README.md.
VARIANTS = ("", "assert", *SANITIZER_VARIANTS)

# The suppression file of each sanitizer in sanitizers/suppressions, keyed by
# its build metadata and its environment variable. An ASan build runs
# LeakSanitizer too.
SANITIZER_SUPPRESSIONS = {
    "ASAN": {"ASAN_OPTIONS": "asan.supp", "LSAN_OPTIONS": "lsan.supp"},
    "UBSAN": {"UBSAN_OPTIONS": "ubsan.supp"},
    "TSAN": {"TSAN_OPTIONS": "tsan.supp"},
}

# Where a sanitizer package installs those files, and the CMake argument that
# makes its binary read them from there. debian/rules installs to this path.
SANITIZER_DIR = f"/usr/share/{BASE_NAME}/sanitizers"
SANITIZER_DIR_ARG = f"-Dsanitizer_suppressions_dir={SANITIZER_DIR}"

# Where those files are in the source tree.
SUPPRESSIONS_SRC_DIR = SRC_DIR / "sanitizers" / "suppressions"

# The package with llvm-symbolizer, which a sanitizer needs to name functions
# and source files. A versioned package such as 'llvm-19' installs only
# 'llvm-symbolizer-19', which a sanitizer does not find, and addr2line cannot
# read the line tables of clang on the older distributions.
SANITIZER_SYMBOLIZER = "llvm"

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


def capture(*command: object, env: dict[str, str] | None = None) -> str:
    """Run a command and return its stdout, stripped.

    @param command The command and its arguments.
    @param env Variables to add to the environment of the command.
    @return The standard output of the command, stripped.
    """
    argv = [str(part) for part in command]
    # stderr is left alone so a failing command explains itself.
    return subprocess.run(
        argv,
        stdout=subprocess.PIPE,
        text=True,
        check=True,
        env={**os.environ, **(env or {})},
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

    A token left without a value fails the build rather than reaching dpkg. A
    token with an empty value that is alone on its line leaves no line.

    @param template The template file.
    @param dest The file to write.
    @param values The value of each token, by token name.
    @return None.
    """
    text = template.read_text()
    for token, value in values.items():
        # A blank line would end the stanza.
        if not value:
            text = re.sub(rf"^@{token}@\n", "", text, flags=re.MULTILINE)
        text = text.replace(f"@{token}@", value)

    missing = sorted(set(TOKEN.findall(text)))
    assert not missing, f"{template}: no value for {', '.join(missing)}"

    # An empty value at the end of a stanza would otherwise leave a blank line,
    # which is what ends a stanza.
    dest.write_text(text.rstrip("\n") + "\n")


def package_name(variant: str) -> str:
    """The binary package name for a variant: '' -> xrpld, 'assert' -> xrpld-assert."""
    return f"{BASE_NAME}-{variant}" if variant else BASE_NAME


def read_version(xrpld: Path, variant: str) -> str:
    """Read the version from the binary that is about to be packaged.

    @param xrpld The binary.
    @param variant The variant that the package is built as.
    @return The version that the binary reports.
    """
    env = sanitizer_environment(variant) if variant in SANITIZER_VARIANTS else {}
    fields = capture(xrpld, "--version", env=env).partition("\n")[0].split()
    assert len(fields) >= 3, f"cannot read a version from {xrpld} --version"
    return fields[2]


def strip_sanitizers(reported: str, variant: str) -> str:
    """Fail unless the binary is built with the sanitizer that the variant names,
    or with none for a variant that names none, and remove those names.

    A sanitizer build appends the names of its sanitizers to the build metadata
    of its version, last, so the trailing names are the binary's sanitizers.
    The metadata of a tag stays.

    @param reported The version that the binary reports.
    @param variant The variant that the package is built as.
    @return The version without the sanitizer names.
    """
    version, _, metadata = reported.partition("+")
    tokens = metadata.split(".")
    built: list[str] = []
    while tokens and tokens[-1] in SANITIZER_VARIANTS.values():
        built.insert(0, tokens.pop())
    expected = [SANITIZER_VARIANTS[variant]] if variant in SANITIZER_VARIANTS else []
    assert built == expected, (
        f"xrpld reports {reported}, so it is built with "
        f"{' and '.join(built) or 'no sanitizer'}, but --variant={variant!r} "
        f"packages a build with {' and '.join(expected) or 'no sanitizer'}"
    )
    if not built:
        return reported
    return f"{version}+{'.'.join(tokens)}" if tokens else version


def sanitizer_suppressions(variant: str) -> dict[str, str]:
    """The suppression files of a sanitizer variant.

    @param variant The sanitizer variant that the package is built as.
    @return The name of each suppression file, by environment variable.
    """
    return SANITIZER_SUPPRESSIONS[SANITIZER_VARIANTS[variant]]


def suppressions_option(path: Path | str) -> str:
    """The sanitizer option that names a suppression file. The path is quoted,
    because a sanitizer ends an unquoted value at a space.

    @param path The path of the suppression file.
    @return The option, in the format of the environment variable.
    """
    assert "'" not in str(path), f"{path} cannot contain a single quote."
    return f"suppressions='{path}'"


def sanitizer_environment(variant: str) -> dict[str, str]:
    """The environment that lets the binary of a sanitizer variant run here.

    The compiled-in paths exist only once the package is installed, so each
    variable names the file in the source tree.

    @param variant The sanitizer variant that the package is built as.
    @return The option that names the suppression file, by environment variable.
    """
    source = SUPPRESSIONS_SRC_DIR
    return {
        variable: suppressions_option(source / name)
        for variable, name in sanitizer_suppressions(variant).items()
    }


def check_sanitizer_dir(xrpld: Path, variant: str) -> None:
    """Fail unless the binary reads its suppression files from SANITIZER_DIR.

    Otherwise the installed binary would stop at startup.

    @param xrpld The binary that is about to be packaged.
    @param variant The sanitizer variant that the package is built as.
    @return None. Raises an AssertionError when a file is read from elsewhere.
    """
    with (
        xrpld.open("rb") as binary,
        mmap.mmap(binary.fileno(), 0, access=mmap.ACCESS_READ) as content,
    ):
        for name in sanitizer_suppressions(variant).values():
            option = suppressions_option(f"{SANITIZER_DIR}/{name}")
            assert content.find(option.encode()) != -1, (
                f"{xrpld} does not read {SANITIZER_DIR}/{name}: "
                f"configure the build with {SANITIZER_DIR_ARG}."
            )


def sanitizer_depends(name: str) -> str:
    """The lines that a sanitizer package adds to the Depends field of control.in.

    A sanitizer needs the debug symbols, which dh_strip moves into the -dbgsym
    package, and a symbolizer to name functions and source files.

    @param name The name of the package.
    @return The lines for its -dbgsym package and SANITIZER_SYMBOLIZER.
    """
    return f" {name}-dbgsym (= ${{binary:Version}}),\n {SANITIZER_SYMBOLIZER},"


def stage_sanitizer_suppressions(dest: Path, variant: str) -> None:
    """Stage the suppression files of the variant's sanitizer in dest/sanitizers.

    @param dest The staging directory of the package.
    @param variant The sanitizer variant that the package is built as.
    @return None.
    """
    staged = dest / "sanitizers"
    staged.mkdir(parents=True, exist_ok=True)
    source = SUPPRESSIONS_SRC_DIR
    for name in sanitizer_suppressions(variant).values():
        shutil.copy2(source / name, staged / name)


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


def stage_debian(dest: Path, name: str, variant: str) -> None:
    """Stage the debian directory for the package name and the variant being built.

    @param dest The debian directory in the staging directory.
    @param name The name of the package.
    @param variant The variant that the package is built as.
    @return None.
    """
    source = SRC_DIR / "package" / "debian"
    shutil.copytree(
        source, dest, ignore=shutil.ignore_patterns("*.in", *DEBIAN_PKG_FILES)
    )

    values = {
        "PKG": name,
        "VARIANT_FIELDS": "" if name == BASE_NAME else DEB_VARIANT_FIELDS,
        "SANITIZER_DEPENDS": (
            sanitizer_depends(name) if variant in SANITIZER_VARIANTS else ""
        ),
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
    """Stage the debian directory and its sources, then build the binary DEBs.

    @param build_dir The directory with the binaries, in which the package is built.
    @param version The version of the package.
    @param reported The version that the binary reports, for the changelog.
    @param pkg_release The release number of the package.
    @param channel The release channel of the package.
    @param epoch The time for the timestamps of the package.
    @param name The name of the package.
    @param variant The variant that the package is built as.
    @return None.
    """
    staging = build_dir / "debbuild" / "source"
    stage_common(build_dir, staging)
    stage_debian(staging / "debian", name, variant)
    if variant in SANITIZER_VARIANTS:
        stage_sanitizer_suppressions(staging, variant)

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

    assert package_type == "deb" or variant not in SANITIZER_VARIANTS, (
        f"the {variant} variant can only be packaged as a DEB: "
        "xrpld.spec does not install the suppression files of a sanitizer."
    )

    check_binaries(build_dir)
    reported = read_version(build_dir / "xrpld", variant)
    # Only the package version drops the sanitizer's metadata: the changelog
    # still records the version the binary reports.
    version = package_version(strip_sanitizers(reported, variant), channel)
    if variant in SANITIZER_VARIANTS:
        check_sanitizer_dir(build_dir / "xrpld", variant)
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
