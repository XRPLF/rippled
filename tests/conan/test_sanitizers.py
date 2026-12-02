"""Offline toolchain smoke test, not a build or verification of rippled.

Run: python3 tests/conan/test_sanitizers.py -v
Requires Conan 2, CMake, Ninja and native Linux clang/clang++ with sanitizer
runtimes on PATH. GCC is used for a rejection test when available.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXTRA_VARIABLES = "&:tools.cmake.cmaketoolchain:extra_variables"
# Each mode has an independent version label and Clang feature.
MODES = {
    "address": ("ASAN", "address_sanitizer"),
    "thread": ("TSAN", "thread_sanitizer"),
    "undefinedbehavior": ("UBSAN", "undefined_behavior_sanitizer"),
    "memory": ("MSAN", "memory_sanitizer"),
}


class SanitizerTest(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.tmp = Path(scratch.name)
        self.env = {
            "PATH": os.environ["PATH"],
            "CONAN_HOME": str(self.tmp / "conan"),
            "CC": "clang",
            "CXX": "clang++",
        }

    def command(
        self, *args: str | Path, check: bool = True, **env: str
    ) -> subprocess.CompletedProcess[str]:
        # The caller decides whether a non-zero exit is a failure.
        result = subprocess.run(
            args,
            check=False,
            cwd=self.tmp,
            env=self.env | env,
            capture_output=True,
            text=True,
        )
        if check:
            self.assertEqual(
                result.returncode, 0, f"{args}\n{result.stdout}{result.stderr}"
            )
        return result

    def profile(
        self, mode: str, name: str = "sanitizers", check: bool = True, **env: str
    ) -> subprocess.CompletedProcess[str]:
        args = ("conan", "profile", "show", "-pr:a", ROOT / "conan/profiles" / name)
        return self.command(*args, "-f", "json", check=check, SANITIZERS=mode, **env)

    def build_and_run(self, source: Path, mode: str, variables: dict[str, str]) -> None:
        tokens = mode.split(",") if mode else []
        label = ".".join(MODES[t][0] for t in tokens) or "plain"
        build = self.tmp / label
        build.mkdir()
        # Check the project macros and the actual instrumentation in both languages.
        checks = []
        for token, (suffix, feature) in MODES.items():
            enabled = int(token in tokens)
            checks.append(
                f"#if defined(XRPL_{suffix}) != {enabled} || "
                f"__has_feature({feature}) != {enabled}\n"
                f'#error "Expected XRPL_{suffix} and {feature} to be {enabled}"\n'
                "#endif\n"
            )
        (build / "expected.h").write_text("".join(checks))
        # Only pass the root consumer's variables. Global dependency flags would
        # mask a failure to propagate flags through the real common target.
        options = [f"-DXRPL_ROOT={ROOT}"]
        options.extend(f"-D{k}={v}" for k, v in variables.items())
        self.command("cmake", "-S", source, "-B", build, "-G", "Ninja", *options)
        self.command("cmake", "--build", build, "--parallel", "2")
        if mode == "memory":
            # An ignorelist entry that applies to every sanitizer would hide
            # uninitialized reads, so MSan builds must not pass the list.
            commands = self.command("ninja", "-C", build, "-t", "commands").stdout
            self.assertNotIn(
                "sanitizers/suppressions/sanitizer-ignorelist.txt", commands
            )
        self.assertEqual(self.command(build / "probe").stdout.splitlines(), [label])

    @unittest.skipUnless(sys.platform == "linux", "Requires native Linux Clang.")
    def test_native_modes(self) -> None:
        source = self.tmp / "src"
        shutil.copytree(HERE / "sanitizer_fixture", source)
        (source / "sanitizers").symlink_to(ROOT / "sanitizers")
        plain = json.loads(self.profile("", name="default").stdout)
        modes = ("", *MODES, "address,undefinedbehavior", "thread,undefinedbehavior")
        for mode in modes:
            with self.subTest(mode=mode or "plain"):
                profile = json.loads(self.profile(mode).stdout)
                self.assertEqual(profile["build"], plain["build"])
                if not mode:
                    self.assertEqual(profile["host"], plain["host"])
                conf = profile["host"]["conf"]
                id_inputs = conf["tools.info.package_id:confs"]
                # C dependencies are instrumented in every sanitizer mode.
                self.assertEqual("tools.build:cflags" in id_inputs, bool(mode))
                if mode == "memory":
                    kinds = ("cflags", "cxxflags", "exelinkflags", "sharedlinkflags")
                    for kind in kinds:
                        key = f"tools.build:{kind}"
                        flags = {f for f in conf[key] if f.startswith("-fsanitize=")}
                        self.assertEqual(flags, {"-fsanitize=memory"}, key)
                        self.assertIn(key, id_inputs)
                self.build_and_run(source, mode, conf.get(EXTRA_VARIABLES, {}))

    @unittest.skipUnless(sys.platform == "linux", "Requires native Linux Clang.")
    def test_memory_is_standalone(self) -> None:
        for mode in (
            "address,memory",
            "memory,thread",
            "memory,undefinedbehavior",
            "memory,memory",
            "memory,unknown",
        ):
            with self.subTest(mode=mode):
                result = self.profile(mode, check=False)
                self.assertNotEqual(result.returncode, 0, f"Accepted {mode}")
                self.assertRegex(result.stderr.lower(), "memory|unknown")

    def test_memory_rejects_unsupported_toolchain(self) -> None:
        cc, cxx = ("gcc", "g++") if sys.platform == "linux" else ("clang", "clang++")
        if not (shutil.which(cc) and shutil.which(cxx)):
            self.skipTest(f"No native {cc}/{cxx} on PATH")
        self.profile("", CC=cc, CXX=cxx)  # Check that the toolchain itself is usable.
        result = self.profile("memory", CC=cc, CXX=cxx, check=False)
        self.assertNotEqual(result.returncode, 0, f"Accepted memory with {cc}")
        self.assertIn("memory", result.stderr.lower())


if __name__ == "__main__":
    unittest.main()
