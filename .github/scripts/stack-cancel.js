// Cancels the CI runs that a failed build in a PR stack makes useless. The
// functions run in `actions/github-script`, which passes the `github` client,
// the `context` and `core`.

/** The pattern that matches the names of the build jobs of a run. */
const BUILD_JOB_PATTERN = / build-test-config \(/;

/** The end of the name of the job that cancels the runs above. */
const CANCEL_JOB_SUFFIX = "/ cancel-stack-above";

/**
 * Returns the ID of the workflow of the current run, so that only runs of the
 * same workflow are looked at.
 *
 * @param github The authenticated Octokit client.
 * @param context The context of the current run.
 * @return The workflow ID.
 */
async function currentWorkflowId(github, context) {
  const { data } = await github.rest.actions.getWorkflowRun({
    ...context.repo,
    run_id: context.runId,
  });
  return data.workflow_id;
}

/**
 * Returns the runs of a workflow for one pull request branch, newest first.
 *
 * @param github The authenticated Octokit client.
 * @param context The context of the current run.
 * @param workflowId The workflow whose runs are returned.
 * @param filter The `branch` or `head_sha` to select the runs by.
 * @return The runs, newest first.
 */
async function listRuns(github, context, workflowId, filter) {
  const { data } = await github.rest.actions.listWorkflowRuns({
    ...context.repo,
    workflow_id: workflowId,
    event: "pull_request",
    per_page: 100,
    ...filter,
  });
  return data.workflow_runs;
}

/**
 * Cancels the runs of all PRs above the current one in its stack. A PR is above
 * another one when its base branch is the head branch of the other one.
 *
 * @param args The `github`, `context` and `core` objects of github-script.
 * @return Nothing.
 */
async function cancelAbove({ github, context, core }) {
  const workflowId = await currentWorkflowId(github, context);
  const seen = new Set();
  const refs = [context.payload.pull_request.head.ref];
  while (refs.length > 0) {
    const base = refs.shift();
    const pulls = await github.paginate(github.rest.pulls.list, {
      ...context.repo,
      state: "open",
      base,
      per_page: 100,
    });
    for (const pull of pulls) {
      if (seen.has(pull.number)) {
        continue;
      }
      seen.add(pull.number);
      refs.push(pull.head.ref);
      const runs = await listRuns(github, context, workflowId, {
        branch: pull.head.ref,
      });
      for (const run of runs.filter((r) => r.status !== "completed")) {
        try {
          await github.rest.actions.cancelWorkflowRun({
            ...context.repo,
            run_id: run.id,
          });
          core.notice(`Cancelled run ${run.html_url} of PR #${pull.number}.`);
        } catch (error) {
          // A run that completed in the meantime cannot be cancelled.
          core.info(`Did not cancel run ${run.id}: ${error.message}`);
        }
      }
    }
  }
}

/**
 * Cancels the current run when a build job of the newest run of the PR below
 * has failed. The PR below has the base SHA of the current PR as its head.
 *
 * @param args The `github`, `context` and `core` objects of github-script.
 * @return Nothing.
 */
async function cancelIfBelowFailed({ github, context, core }) {
  const pull = context.payload.pull_request;
  const workflowId = await currentWorkflowId(github, context);
  const runs = await listRuns(github, context, workflowId, {
    head_sha: pull.base.sha,
  });
  if (runs.length === 0) {
    core.info(`No run found for ${pull.base.sha}, the PR below.`);
    return;
  }
  const below = runs[0];
  const jobs = await github.paginate(
    github.rest.actions.listJobsForWorkflowRun,
    { ...context.repo, run_id: below.id, per_page: 100 },
  );
  const failed = jobs.filter(
    (job) =>
      BUILD_JOB_PATTERN.test(job.name) &&
      !job.name.endsWith(CANCEL_JOB_SUFFIX) &&
      job.conclusion === "failure",
  );
  if (failed.length === 0) {
    core.info(`No build job failed in run ${below.html_url} of the PR below.`);
    return;
  }
  core.notice(
    `Cancelling this run, because build job "${failed[0].name}" failed in run ${below.html_url} of the PR below.`,
  );
  await github.rest.actions.cancelWorkflowRun({
    ...context.repo,
    run_id: context.runId,
  });
}

module.exports = { cancelAbove, cancelIfBelowFailed };
