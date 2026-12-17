#!/usr/bin/env python3
"""
Cancels the CI runs that a failed build or check in a PR stack makes useless.

A PR in a stack contains the code of the PRs below it, so when a build fails in
one PR, the builds of the PRs above it will most likely fail the same way. When
a build or a check fails in one PR, the PRs above it must be rebased onto its
fix commit, which starts new runs for them in any case. The script has two
commands:

* `above`: cancels the runs of all PRs above the current PR in its stack.
* `if-below-failed`: cancels the current run when a build or check job of the
  newest run of the PR below has failed.

It reads the event and the run from the environment that GitHub Actions sets,
and it calls the REST API with `GITHUB_TOKEN`, which needs `actions: write` and
`pull-requests: read`.
"""

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from collections.abc import Iterator
from typing import Any, Protocol

API_URL = "https://api.github.com"

# The pattern that matches the names of the build and check jobs of a run,
# and the end of the names of the jobs that cancel the runs above, which the
# pattern must not count.
CANCELLING_JOB_PATTERN = re.compile(
    r"/ build-test-config \(|^(check-autogen|check-levelization|clang-tidy|rust) / "
)
CANCEL_JOB_SUFFIX = "/ cancel-stack-above"

# The runs that this script looks at are those of the PR workflow.
EVENT = "pull_request"
PAGE_SIZE = 100

Json = dict[str, Any]


class Api(Protocol):
    """The GitHub REST API calls that the commands use."""

    def workflow_id(self, run_id: int) -> int:
        """
        Get the ID of the workflow of a run.

        Args:
            run_id: The run to look up.

        Returns:
            The workflow ID of the run.
        """
        ...

    def runs(self, workflow_id: int, **query: str) -> list[Json]:
        """
        Get the newest PR runs of a workflow, newest first.

        Args:
            workflow_id: The workflow whose runs are returned.
            query: The `branch` or `head_sha` to select the runs by.

        Returns:
            Up to one page of runs.
        """
        ...

    def jobs(self, run_id: int) -> list[Json]:
        """
        Get all jobs of the latest attempt of a run.

        Args:
            run_id: The run whose jobs are returned.

        Returns:
            The jobs.
        """
        ...

    def open_pulls(self, base: str) -> list[Json]:
        """
        Get all open PRs with a base branch.

        Args:
            base: The base branch of the PRs.

        Returns:
            The PRs.
        """
        ...

    def cancel(self, run_id: int) -> None:
        """
        Cancel a run.

        Args:
            run_id: The run to cancel.

        Raises:
            urllib.error.HTTPError: The run cannot be cancelled, for example
                because it is complete.
        """
        ...


class GitHub:
    """The GitHub REST API of one repository, called with a token."""

    def __init__(self, repository: str, token: str) -> None:
        """
        Create the client.

        Args:
            repository: The repository as `owner/name`.
            token: The token that authorizes the calls.
        """
        self.base = f"{API_URL}/repos/{repository}"
        self.token = token

    def _request(self, method: str, url: str) -> tuple[Any, dict[str, str]]:
        """
        Send one request.

        Args:
            method: The HTTP method.
            url: The full URL, with its query.

        Returns:
            The decoded JSON body, or None when it is empty, and the headers.
        """
        request = urllib.request.Request(
            url,
            method=method,
            headers={
                "Accept": "application/vnd.github+json",
                "Authorization": f"Bearer {self.token}",
                "X-GitHub-Api-Version": "2022-11-28",
            },
        )
        with urllib.request.urlopen(request, timeout=30) as response:
            body = response.read()
            return (json.loads(body) if body else None), dict(response.headers)

    def _url(self, path: str, query: dict[str, str | int]) -> str:
        """
        Build the URL of a repository endpoint.

        Args:
            path: The path below the repository.
            query: The query parameters.

        Returns:
            The full URL.
        """
        return f"{self.base}{path}?{urllib.parse.urlencode(query)}"

    def _pages(self, url: str, key: str | None) -> Iterator[Json]:
        """
        Get the items of all pages of a list endpoint.

        Args:
            url: The URL of the first page.
            key: The key of the list in each page, or None when each page is
                the list itself.

        Returns:
            An iterator over the items.
        """
        next_url: str | None = url
        while next_url:
            body, headers = self._request("GET", next_url)
            yield from body[key] if key else body
            match = re.search(r'<([^>]+)>;\s*rel="next"', headers.get("Link", ""))
            next_url = match.group(1) if match else None

    def workflow_id(self, run_id: int) -> int:
        body, _ = self._request("GET", self._url(f"/actions/runs/{run_id}", {}))
        return int(body["workflow_id"])

    def runs(self, workflow_id: int, **query: str) -> list[Json]:
        params: dict[str, str | int] = {
            "event": EVENT,
            "per_page": PAGE_SIZE,
            **query,
        }
        url = self._url(f"/actions/workflows/{workflow_id}/runs", params)
        body, _ = self._request("GET", url)
        return list(body["workflow_runs"])

    def jobs(self, run_id: int) -> list[Json]:
        url = self._url(f"/actions/runs/{run_id}/jobs", {"per_page": PAGE_SIZE})
        return list(self._pages(url, "jobs"))

    def open_pulls(self, base: str) -> list[Json]:
        params: dict[str, str | int] = {
            "state": "open",
            "base": base,
            "per_page": PAGE_SIZE,
        }
        return list(self._pages(self._url("/pulls", params), None))

    def cancel(self, run_id: int) -> None:
        self._request("POST", self._url(f"/actions/runs/{run_id}/cancel", {}))


def notice(message: str) -> None:
    """
    Show a message as a notice annotation of the job.

    Args:
        message: The message.
    """
    print(f"::notice::{message}")


def cancel_above(api: Api, pull: Json, run_id: int) -> list[int]:
    """
    Cancel the runs of all PRs above a PR in its stack that are not complete. A
    PR is above another one when its base branch is the head branch of the
    other one.

    Args:
        api: The API to call.
        pull: The PR of the current run, as in the event.
        run_id: The current run, whose workflow the cancelled runs belong to.

    Returns:
        The IDs of the cancelled runs.
    """
    workflow_id = api.workflow_id(run_id)
    cancelled: list[int] = []
    seen: set[int] = set()
    refs = [pull["head"]["ref"]]
    while refs:
        for above in api.open_pulls(refs.pop(0)):
            if above["number"] in seen:
                continue
            seen.add(above["number"])
            refs.append(above["head"]["ref"])
            for run in api.runs(workflow_id, branch=above["head"]["ref"]):
                if run["status"] == "completed":
                    continue
                try:
                    api.cancel(run["id"])
                except urllib.error.HTTPError as error:
                    # A run that completed in the meantime cannot be cancelled.
                    print(f"Did not cancel run {run['id']}: {error}")
                    continue
                cancelled.append(run["id"])
                notice(f"Cancelled run {run['html_url']} of PR #{above['number']}.")
    return cancelled


def is_cancelling_failure(job: Json) -> bool:
    """
    Tell whether a job is a build or check job that failed.

    Args:
        job: The job.

    Returns:
        True when the job is a failed build or check job.
    """
    name = str(job["name"])
    return (
        CANCELLING_JOB_PATTERN.search(name) is not None
        and not name.endswith(CANCEL_JOB_SUFFIX)
        and job["conclusion"] == "failure"
    )


def cancel_if_below_failed(api: Api, pull: Json, run_id: int) -> bool:
    """
    Cancel the current run when a build or check job of the newest run of the
    PR below has failed. The PR below has the base SHA of the current PR as its head.

    Args:
        api: The API to call.
        pull: The PR of the current run, as in the event.
        run_id: The current run.

    Returns:
        True when the current run was cancelled.
    """
    sha = pull["base"]["sha"]
    runs = api.runs(api.workflow_id(run_id), head_sha=sha)
    if not runs:
        print(f"No run found for {sha}, the PR below.")
        return False
    below = runs[0]
    failed = [job for job in api.jobs(below["id"]) if is_cancelling_failure(job)]
    if not failed:
        print(
            f"No build or check job failed in run {below['html_url']} of the PR below."
        )
        return False
    notice(
        f'Cancelling this run, because job "{failed[0]["name"]}" failed '
        f"in run {below['html_url']} of the PR below."
    )
    api.cancel(run_id)
    return True


def main() -> int:
    """
    Run the command that the arguments name.

    Returns:
        The exit code.
    """
    parser = argparse.ArgumentParser(
        description=(
            "Cancel the CI runs that a failed build or check in a PR stack"
            " makes useless."
        )
    )
    parser.add_argument("command", choices=["above", "if-below-failed"])
    args = parser.parse_args()

    with open(os.environ["GITHUB_EVENT_PATH"]) as file:
        pull = json.load(file)["pull_request"]
    api = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_TOKEN"])
    run_id = int(os.environ["GITHUB_RUN_ID"])
    if args.command == "above":
        cancel_above(api, pull, run_id)
    else:
        cancel_if_below_failed(api, pull, run_id)
    return 0


if __name__ == "__main__":
    sys.exit(main())
