#!/usr/bin/env python3
"""
Tests for stack_cancel.py, against a fake GitHub API.
"""

import contextlib
import io
import sys
import urllib.error
from email.message import Message
from typing import Any

import stack_cancel as sc

WORKFLOW_ID = 7
CURRENT_RUN = 99
BUILD_JOB = "build-test (linux) / build-test-config (gcc, -Dtests=ON) / gcc"
CANCEL_JOB = (
    "build-test (linux) / build-test-config (gcc, -Dtests=ON)"
    " / cancel-later-prs / cancel-later-prs"
)
CLANG_TIDY_CANCEL_JOB = "cancel-later-prs-clang-tidy / cancel-later-prs"


def pull(head: str = "a", base_sha: str = "sha-previous") -> sc.Json:
    return {"head": {"ref": head}, "base": {"sha": base_sha}}


def run(run_id: int, status: str = "in_progress") -> sc.Json:
    return {"id": run_id, "status": status, "html_url": f"url-{run_id}"}


def job(name: str, conclusion: str | None) -> sc.Json:
    return {"name": name, "conclusion": conclusion}


class FakeApi:
    """An API with fixed PRs, runs and jobs, which records the cancels."""

    def __init__(
        self,
        pulls: dict[str, list[sc.Json]] | None = None,
        runs_by_branch: dict[str, list[sc.Json]] | None = None,
        runs_by_sha: dict[str, list[sc.Json]] | None = None,
        jobs_by_run: dict[int, list[sc.Json]] | None = None,
        completed: set[int] | None = None,
    ) -> None:
        self.pulls = pulls or {}
        self.runs_by_branch = runs_by_branch or {}
        self.runs_by_sha = runs_by_sha or {}
        self.jobs_by_run = jobs_by_run or {}
        self.completed = completed or set()
        self.cancelled: list[int] = []

    def workflow_id(self, run_id: int) -> int:
        assert run_id == CURRENT_RUN
        return WORKFLOW_ID

    def runs(self, workflow_id: int, **query: str) -> list[sc.Json]:
        assert workflow_id == WORKFLOW_ID
        if "branch" in query:
            return self.runs_by_branch.get(query["branch"], [])
        return self.runs_by_sha.get(query["head_sha"], [])

    def jobs(self, run_id: int) -> list[sc.Json]:
        return self.jobs_by_run.get(run_id, [])

    def open_pulls(self, base: str) -> list[sc.Json]:
        return self.pulls.get(base, [])

    def cancel(self, run_id: int) -> None:
        if run_id in self.completed:
            raise urllib.error.HTTPError("url", 409, "Conflict", Message(), None)
        self.cancelled.append(run_id)


def stack_of_three() -> dict[str, list[sc.Json]]:
    """The PRs after branch `a`: `b` is based on `a`, and `c` on `b`."""
    return {
        "a": [{"number": 2, "head": {"ref": "b"}}],
        "b": [{"number": 3, "head": {"ref": "c"}}],
    }


def test_later_cancels_every_later_pr() -> None:
    api = FakeApi(
        pulls=stack_of_three(),
        runs_by_branch={
            "b": [run(21), run(20, "completed")],
            "c": [run(31, "queued"), run(30, "pending")],
        },
    )
    assert sc.cancel_later(api, pull("a"), CURRENT_RUN) == [21, 31, 30]
    assert api.cancelled == [21, 31, 30]


def test_later_skips_a_run_that_completes_before_the_cancel() -> None:
    api = FakeApi(
        pulls=stack_of_three(),
        runs_by_branch={"b": [run(21)], "c": [run(31)]},
        completed={21},
    )
    assert sc.cancel_later(api, pull("a"), CURRENT_RUN) == [31]


def test_later_does_nothing_for_the_last_pr() -> None:
    api = FakeApi(pulls=stack_of_three())
    assert sc.cancel_later(api, pull("c"), CURRENT_RUN) == []


def test_later_visits_each_pr_once() -> None:
    pulls: dict[str, list[sc.Json]] = {
        "a": [{"number": 2, "head": {"ref": "b"}}],
        "b": [{"number": 2, "head": {"ref": "b"}}],
    }
    api = FakeApi(pulls=pulls, runs_by_branch={"b": [run(21)]})
    assert sc.cancel_later(api, pull("a"), CURRENT_RUN) == [21]


def test_previous_failed_build_cancels_this_run() -> None:
    api = FakeApi(
        runs_by_sha={"sha-previous": [run(50), run(49, "completed")]},
        jobs_by_run={50: [job(BUILD_JOB, "failure")]},
    )
    assert sc.cancel_if_previous_failed(api, pull(), CURRENT_RUN)
    assert api.cancelled == [CURRENT_RUN]


def test_previous_failed_check_cancels_this_run() -> None:
    checks = [
        "check-autogen / autogen",
        "check-levelization / levelization",
        "clang-tidy / Run clang tidy",
        "rust / clippy",
    ]
    for check in checks:
        api = FakeApi(
            runs_by_sha={"sha-previous": [run(50)]},
            jobs_by_run={50: [job(BUILD_JOB, "success"), job(check, "failure")]},
        )
        assert sc.cancel_if_previous_failed(api, pull(), CURRENT_RUN), check
        assert api.cancelled == [CURRENT_RUN], check


def test_previous_other_failures_do_not_cancel() -> None:
    api = FakeApi(
        runs_by_sha={"sha-previous": [run(50)]},
        jobs_by_run={
            50: [
                job("package / install deb", "failure"),
                job("notify-clio", "failure"),
                job("passed", "failure"),
                job(CANCEL_JOB, "failure"),
                job(CLANG_TIDY_CANCEL_JOB, "failure"),
                job(BUILD_JOB, None),
            ]
        },
    )
    assert not sc.cancel_if_previous_failed(api, pull(), CURRENT_RUN)
    assert api.cancelled == []


def test_previous_only_the_newest_run_counts() -> None:
    api = FakeApi(
        runs_by_sha={"sha-previous": [run(50), run(49, "completed")]},
        jobs_by_run={50: [job(BUILD_JOB, "success")], 49: [job(BUILD_JOB, "failure")]},
    )
    assert not sc.cancel_if_previous_failed(api, pull(), CURRENT_RUN)


def test_previous_without_a_run_does_not_cancel() -> None:
    api = FakeApi()
    assert not sc.cancel_if_previous_failed(api, pull(), CURRENT_RUN)
    assert api.cancelled == []


def main() -> int:
    tests: list[tuple[str, Any]] = sorted(
        (name, fn)
        for name, fn in globals().items()
        if name.startswith("test_") and callable(fn)
    )
    failed = 0
    for name, fn in tests:
        # The output of a test is only shown when it fails, because GitHub turns
        # the `::notice::` lines of the script into annotations of the run.
        output = io.StringIO()
        try:
            with contextlib.redirect_stdout(output):
                fn()
            print(f"PASS {name}")
        except Exception as exc:  # noqa: BLE001
            failed += 1
            print(f"FAIL {name}: {exc!r}")
            print(output.getvalue().replace("::", ": :"), end="")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
