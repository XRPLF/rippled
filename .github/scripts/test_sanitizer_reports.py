#!/usr/bin/env python3
# cspell:words execing
"""
Tests for limit-sanitizer-reports.sh and report-sanitizer-findings.sh, and for
the patterns of sanitizer-report-pattern.sh that both scripts use.

Run directly (no test framework needed):
    ./.github/scripts/test_sanitizer_reports.py
or under pytest:
    pytest .github/scripts/test_sanitizer_reports.py
"""

import select
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
LIMIT = SCRIPTS / "limit-sanitizer-reports.sh"
REPORT = SCRIPTS / "report-sanitizer-findings.sh"
TIMEOUT_SECONDS = 60

ASAN = (
    "==4242==ERROR: AddressSanitizer: heap-use-after-free on address "
    "0x602000000010 at pc 0x0000004f5b3c bp 0x7ffd1a2b3c40 sp 0x7ffd1a2b3c38"
)
LSAN = "==4242==ERROR: LeakSanitizer: detected memory leaks"
MSAN = "==4242==WARNING: MemorySanitizer: use-of-uninitialized-value"
TSAN = "WARNING: ThreadSanitizer: data race (pid=4242)"
UBSAN = (
    "/src/libxrpl/basics/Number.cpp:214:17: runtime error: signed integer "
    "overflow: 2147483647 + 1 cannot be represented in type 'int'"
)
CRASH = (
    "==4242==ERROR: AddressSanitizer: SEGV on unknown address 0x000000000000 "
    "(pc 0x55d5c0a1b2c3 bp 0x7ffc8d0e4a10 sp 0x7ffc8d0e49f0 T0)"
)
DOUBLE_FREE = (
    "==4242==ERROR: AddressSanitizer: attempting double-free on 0x602000000010 "
    "in thread T0:"
)
ALLOCATION = (
    "==4242==ERROR: AddressSanitizer: requested allocation size "
    "0xffffffffffffff00 (0xffffffffffffff80 after adjustments for alignment, "
    "red zones etc.) exceeds maximum supported size of 0x10000000000 (thread T0)"
)
BOUNDS = (
    "/src/libxrpl/basics/Number.cpp:99:5: runtime error: index 10 out of "
    "bounds for type 'int[4]'"
)
# The first line of a report of each sanitizer, and its kind in the summary.
KINDS = {
    ASAN: "AddressSanitizer: heap-use-after-free",
    LSAN: "LeakSanitizer: detected memory leaks",
    MSAN: "MemorySanitizer: use-of-uninitialized-value",
    TSAN: "ThreadSanitizer: data race",
    UBSAN: "UndefinedBehaviorSanitizer: signed integer overflow",
    CRASH: "AddressSanitizer: SEGV",
    DOUBLE_FREE: "AddressSanitizer: attempting double-free",
    ALLOCATION: (
        "AddressSanitizer: requested allocation size N (N after adjustments "
        "for alignment, red zones etc.) exceeds maximum supported size of N "
        "(thread T0)"
    ),
    BOUNDS: "UndefinedBehaviorSanitizer: index N out of bounds for type 'int[N]'",
}
TSAN_RESTART = (
    "WARNING: ThreadSanitizer: memory layout is incompatible, "
    "possibly due to high-entropy ASLR."
)
# Lines of a test log that are not the first line of a report.
NOT_REPORTS = (
    "[ RUN      ] Number.overflow",
    TSAN_RESTART,
    "Re-execing with fixed virtual address space.",
    r"The log of the tests is D:\a\xrpld\build\tests\new.log",
    "READ of size 4 at 0x602000000010 thread T0",
    "    #0 0x4f5b3b in main /src/libxrpl/basics/Number.cpp:214:17",
    "SUMMARY: AddressSanitizer: heap-use-after-free Number.cpp:214:17 in main",
    "SUMMARY: ThreadSanitizer: data race Number.cpp:214:17 in main",
    "terminate called after throwing an instance of 'std::runtime_error'",
    "  what():  ledger: runtime error: no position",
    "[       OK ] Number.overflow (0 ms)",
)
FINDINGS_PREFIX = "::error title=Sanitizer findings::"
LIMIT_PREFIX = "::error title=Sanitizer report limit::"


def text(lines: tuple[str, ...] | list[str]) -> str:
    """Join lines into the content of a log.

    @param lines The lines, without line ends.
    @return The lines, each with a line end.
    """
    return "".join(f"{line}\n" for line in lines)


def limit(log: Path, count: int, stdin: str) -> subprocess.CompletedProcess[str]:
    """Run limit-sanitizer-reports.sh.

    @param log The log that the script writes.
    @param count The limit of the number of reports.
    @param stdin The standard input of the script.
    @return The completed process, with its standard output and status.
    """
    return subprocess.run(
        [LIMIT, log, str(count)],
        input=stdin,
        check=False,
        stdout=subprocess.PIPE,
        text=True,
        timeout=TIMEOUT_SECONDS,
    )


def report(*logs: Path) -> subprocess.CompletedProcess[str]:
    """Run report-sanitizer-findings.sh.

    @param logs The logs that the script reads.
    @return The completed process, with its standard output and status.
    """
    return subprocess.run(
        [REPORT, *logs],
        check=False,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=TIMEOUT_SECONDS,
    )


def stop_message(count: int) -> str:
    """Give the message of limit-sanitizer-reports.sh when it stops.

    @param count The limit of the number of reports.
    @return The message.
    """
    return f"Stopped the tests after {count} sanitizer reports."


def test_report_names_the_kind_of_each_sanitizer() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        for line, kind in KINDS.items():
            log.write_text(text([*NOT_REPORTS, line]))
            result = report(log)
            assert result.returncode == 1, (line, result)
            expected = f"{FINDINGS_PREFIX}1 reports: 1 {kind}\n"
            assert result.stdout == expected, (line, result.stdout)


def test_report_counts_each_kind() -> None:
    # Two reports of one kind differ in their addresses, numbers and process ids.
    races = [TSAN, TSAN.replace("4242", "77"), TSAN.replace("4242", "1")]
    bounds = [BOUNDS, BOUNDS.replace("index 10", "index -1").replace("[4]", "[8]")]
    overflow = UBSAN.replace("2147483647 + 1", "-2147483648 - 5")
    with tempfile.TemporaryDirectory() as tmp:
        first, second = Path(tmp) / "first.log", Path(tmp) / "second.log"
        first.write_text(text([*races, ASAN, *NOT_REPORTS, bounds[0], UBSAN]))
        second.write_text(text([bounds[1], overflow, races[0], overflow]))
        result = report(first, second)
    assert result.returncode == 1, result
    expected = (
        f"{FINDINGS_PREFIX}10 reports: 4 {KINDS[TSAN]}, 3 {KINDS[UBSAN]}, "
        f"2 {KINDS[BOUNDS]}, 1 {KINDS[ASAN]}\n"
    )
    assert result.stdout == expected, result.stdout


def test_report_of_a_log_with_no_report() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        log.write_text(text(NOT_REPORTS))
        result = report(log)
    assert result.returncode == 0, result
    assert result.stdout == "No sanitizer findings.\n", result.stdout


def test_report_skips_a_missing_log() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        missing, log = Path(tmp) / "missing.log", Path(tmp) / "tests.log"
        result = report(missing)
        assert result.returncode == 0, result
        assert result.stdout == "No sanitizer findings.\n", result.stdout

        log.write_text(text([TSAN]))
        result = report(missing, log)
        assert result.returncode == 1, result
        expected = f"{FINDINGS_PREFIX}1 reports: 1 {KINDS[TSAN]}\n"
        assert result.stdout == expected, result.stdout


def test_report_keeps_the_detail_of_an_undefined_behavior_report() -> None:
    # The text " on address" is also in a report of AddressSanitizer, which
    # loses the text that follows it. A type name with a namespace has colons.
    details = [
        f"member {access} address {{}} which does not point to an object of type '{name}'"
        for access, name in (
            ("call on", "xrpl::Foo"),
            ("access within", "xrpl::Bar"),
            ("call on", "xrpl::Baz"),
        )
    ]
    lines = [
        f"/src/a.cpp:{number}:5: runtime error: {detail.format(f'0x6020000000{number}')}"
        for number, detail in zip((10, 20, 30), details, strict=True)
    ]
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        log.write_text(text(lines))
        result = report(log)
    assert result.returncode == 1, result
    prefix = f"{FINDINGS_PREFIX}3 reports: "
    assert result.stdout.startswith(prefix), result.stdout
    # The three kinds have the same count, so their order is not fixed.
    kinds = sorted(result.stdout.removeprefix(prefix).rstrip("\n").split(", "))
    expected = sorted(
        f"1 UndefinedBehaviorSanitizer: {detail.format('N')}" for detail in details
    )
    assert kinds == expected, result.stdout


def test_report_with_no_log_fails() -> None:
    result = report()
    assert result.returncode == 1, result
    assert result.stdout == "", result.stdout
    assert "usage: " in result.stderr, result.stderr


def test_limit_copies_a_log_below_the_limit() -> None:
    lines = text([*NOT_REPORTS, *KINDS, TSAN_RESTART])
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        log.write_text("The content of an earlier run.\n")
        result = limit(log, len(KINDS), lines)
        assert result.returncode == 0, result
        assert result.stdout == lines, result.stdout
        assert log.read_text() == lines


def test_limit_copies_a_last_line_with_no_line_end() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        result = limit(log, 1, "first\nlast")
        assert result.returncode == 0, result
        assert result.stdout == "first\nlast\n", result.stdout
        assert log.read_text() == "first\nlast\n"


def test_limit_copies_a_line_while_the_input_is_open() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        with subprocess.Popen(
            [LIMIT, log, "1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE
        ) as limiter:
            assert limiter.stdin and limiter.stdout
            try:
                limiter.stdin.write(b"first\n")
                limiter.stdin.flush()
                ready, _, _ = select.select([limiter.stdout], [], [], 10)
                assert ready, "no output while the input is open"
                assert limiter.stdout.readline() == b"first\n"
                # The script writes a line to the log first.
                assert log.read_text() == "first\n"
            finally:
                limiter.kill()


def test_limit_stops_at_each_sanitizer() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        for line in KINDS:
            result = limit(log, 0, text([*NOT_REPORTS, line, "after"]))
            assert result.returncode == 1, (line, result)
            assert log.read_text() == text([*NOT_REPORTS, stop_message(0)]), line


def test_limit_stops_before_the_report_that_exceeds_it() -> None:
    kept = [TSAN, "first", TSAN_RESTART, ASAN, "second"]
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        result = limit(log, 2, text([*kept, UBSAN, "third", MSAN]))
        assert result.returncode == 1, result
        expected = text([*kept, f"{LIMIT_PREFIX}{stop_message(2)}"])
        assert result.stdout == expected, result.stdout
        assert log.read_text() == text([*kept, stop_message(2)])

        # The message in the log is not a report.
        result = report(log)
        expected = f"{FINDINGS_PREFIX}2 reports: 1 {KINDS[TSAN]}, 1 {KINDS[ASAN]}\n"
        assert result.stdout == expected, result.stdout


def test_limit_writes_a_log_with_a_backslash_in_its_path() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / r"a\tests\new.log"
        result = limit(log, 1, text([TSAN, ASAN]))
        assert result.returncode == 1, result
        assert [path.name for path in Path(tmp).iterdir()] == [log.name]
        assert log.read_text() == text([TSAN, stop_message(1)])


def test_limit_ends_the_writer_with_sigpipe() -> None:
    # The input is much larger than a pipe buffer, so the writer cannot finish
    # before the script stops.
    program = f'BEGIN {{ for (i = 0; i < 500000; i++) print "{TSAN}" }}'
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "tests.log"
        with (
            subprocess.Popen(["awk", program], stdout=subprocess.PIPE) as writer,
            subprocess.Popen(
                [LIMIT, log, "3"], stdin=writer.stdout, stdout=subprocess.PIPE
            ) as limiter,
        ):
            assert writer.stdout
            writer.stdout.close()
            try:
                limiter.communicate(timeout=TIMEOUT_SECONDS)
                writer.wait(timeout=TIMEOUT_SECONDS)
            finally:
                limiter.kill()
                writer.kill()
        assert limiter.returncode == 1, limiter.returncode
        assert writer.returncode == -signal.SIGPIPE, writer.returncode
        assert log.read_text() == text([TSAN] * 3 + [stop_message(3)])


def main() -> int:
    """Run each test of this file.

    @return 0 if all tests pass or the system is Windows, else 1.
    """
    # Windows cannot start a shell script directly, and it has no SIGPIPE.
    if sys.platform == "win32":
        print("Skipped: the tests need a POSIX system.")
        return 0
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
