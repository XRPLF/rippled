The XRP Ledger has many and diverse stakeholders, and everyone deserves
a chance to contribute meaningful changes to the code that runs the
XRPL.

# Contributing

We assume you are familiar with the general practice of [making
contributions on GitHub][contrib]. This file includes only special
instructions specific to this project.

## Before you start

The following branches exist in the main project repository:

- `develop`: The latest set of unreleased features, and the most common
  starting point for contributions.
- `staging/*` (e.g. `staging/3.4.x`): Staging branches, one per release line,
  where fixes for that line are developed.
- `release/*` (e.g. `release/3.4.x`): Release branches, one per release line,
  holding the latest public release candidate or release for that line.
  Releases are published as [tagged releases](https://github.com/XRPLF/rippled/releases).

See [RELEASING.md](./RELEASING.md) for how these branches are used.

The tip of each branch must be signed. In order for GitHub to sign a
squashed commit that it builds from your pull request, GitHub must know
your verifying key. Please set up [signature verification][signing].

In general, external contributions should be developed in your personal
[fork][forking]. Contributions from developers with write permissions
should be done in [the main repository][xrpld] in a branch with
a permitted prefix. Permitted prefixes are:

- XLS-[a-zA-Z0-9]+/.+
  - e.g. XLS-0033d/mpt-clarify-STEitherAmount
- [GitHub username]/.+
  - e.g. JoelKatz/fix-rpc-webhook-queue
- [Organization name]/.+
  - e.g. ripple/antithesis

Regardless of where the branch is created, please open a _draft_ pull
request as soon as possible after pushing the branch to Github, to
increase visibility, and ease feedback during the development process.

## Major contributions

If your contribution is a major feature or breaking change, then you
must first write an XRP Ledger Standard (XLS) describing it. Go to
[XRPL-Standards](https://github.com/XRPLF/XRPL-Standards/discussions),
choose the next available standard number, and open a discussion with an
appropriate title to propose your draft standard.

When you submit a pull request, please link the corresponding XLS in the
description. An XLS still in `Draft` status is considered a
work-in-progress and open for discussion. Please allow time for
questions, suggestions, and changes to the XLS draft. It is the
responsibility of the XLS author to update the draft to match the final
implementation when its corresponding pull request is merged, unless the
author delegates that responsibility to others.

Any amendment or major RPC change requires either a new XLS or an update
to an existing XLS. Neither change will be released (in an amendment's
case, marked as `Supported::yes`) until the corresponding XLS's status
is `Final`.

## AI coding agents

[`AGENTS.md`](./AGENTS.md) holds shared, checked-in guidance for AI coding agents working in this repository — build/test/lint commands and architecture notes. Additional `AGENTS.md` files may exist in subdirectories to give agents context specific to that part of the codebase. Claude Code reads `AGENTS.md` directly, so no `CLAUDE.md` symlink is needed.

If you want to give an agent personal instructions that shouldn't be shared with other contributors (e.g. your own workflow preferences), those are gitignored, not checked in:

- `CLAUDE.local.md` — read by Claude Code alongside `AGENTS.md`.
- `AGENTS.override.md` — read by AGENTS.md-compatible tools that support a personal override file layered on top of `AGENTS.md`.

Likewise, `.claude/settings.local.json` is for personal, untracked Claude Code settings, while `.claude/settings.json` is shared.

## Before making a pull request

(Or marking a draft pull request as ready.)

Changes that alter transaction processing must be guarded by an
[Amendment](https://xrpl.org/amendments.html).
All other changes that maintain the existing behavior do not need an
Amendment.

Ensure that your code compiles according to the build instructions in
[`BUILD.md`](./BUILD.md).

Please write tests for your code.
If your test can be run offline, in under 60 seconds, then it can be an
automatic test run by `xrpld --unittest`.
Otherwise, it must be a manual test.

C++ code must follow the [C++ guidelines](./docs/cpp/guidelines.md),
including where new source files go and header levelization.

The source must be formatted according to the style guide below. The easiest
way to satisfy this is to install the [`pre-commit`](#pre-commit-hooks) hooks,
which format and lint your changes automatically on every commit.

Changes should be usually squashed down into a single commit.
Some larger or more complicated change sets make more sense,
and are easier to review if organized into multiple logical commits.
Either way, all commits should fit the following criteria:

- Changes should be presented in a single commit or a logical
  sequence of commits.
  Specifically, chronological commits that simply
  reflect the history of how the author implemented
  the change, "warts and all", are not useful to
  reviewers.
- Every commit should have a [good message](#good-commit-messages).
  to explain a specific aspects of the change.
- Every commit should be signed.
- Every commit should be well-formed (builds successfully,
  unit tests passing), as this helps to resolve merge
  conflicts, and makes it easier to use `git bisect`
  to find bugs.

### Good commit messages

Refer to
["How to Write a Git Commit Message"](https://cbea.ms/git-commit/)
for general rules on writing a good commit message.

tl;dr

> 1. Separate subject from body with a blank line.
> 2. Limit the subject line to 50 characters.
>    - [...]shoot for 50 characters, but consider 72 the hard limit.
> 3. Capitalize the subject line.
> 4. Do not end the subject line with a period.
> 5. Use the imperative mood in the subject line.
>    - A properly formed Git commit subject line should always be able
>      to complete the following sentence: "If applied, this commit will
>      _your subject line here_".
> 6. Wrap the body at 72 characters.
> 7. Use the body to explain what and why vs. how.

## Pull requests

In general, pull requests use `develop` as the base branch.

The exceptions are fixes for an existing release line,
which use that line's staging branch (e.g. `staging/3.4.x`) as the base.

If your changes are not quite ready, but you want to make it easily available
for preliminary examination or review, you can create a "Draft" pull request.
While a pull request is marked as a "Draft", you can rebase or reorganize the
commits in the pull request as desired.

Github pull requests are created as "Ready" by default, or you can mark
a "Draft" pull request as "Ready".
Once a pull request is marked as "Ready",
any changes must be added as new commits. Do not
force-push to a branch in a pull request under review.
(This includes rebasing your branch onto the updated base branch.
Use a merge operation, instead or hit the "Update branch" button
at the bottom of the Github PR page.)
This preserves the ability for reviewers to filter changes since their last
review.

A pull request must obtain **approvals from at least two reviewers**
before it can be considered for merge by a Maintainer.
Maintainers retain discretion to require more approvals if they feel the
credibility of the existing approvals is insufficient.

Pull requests must be merged by [squash-and-merge][squash]
to preserve a linear history for the `develop` branch.

### Type of Change

In addition to those guidelines, please start your PR title with one of the following:

- `build:` - The changes _only_ affect the build process, including CMake and/or Conan settings.
- `feat`: New feature (change which adds functionality).
- `fix:` - The primary purpose is to fix an existing bug.
- `docs:` - The changes _only_ affect documentation.
- `test:` - The changes _only_ affect unit tests.
- `ci`: Continuous Integration (changes to our CI configuration files and scripts).
- `style`: Code style (formatting).
- `refactor:` - The changes refactor code without affecting functionality.
- `perf:` - The primary purpose is performance improvements.
- `chore:` - Other tasks that don't affect the binary, but don't fit any of the other cases. e.g. `git` settings, `clang-tidy`, removing dead code, dropping support for older tooling.

First letter after the type prefix should be capitalized, and the type prefix should be followed by a colon and a space. e.g. `feat: Add support for Borrowing Protocol`.

### CI labels

The labels on a pull request select which build configurations CI runs for
it. `.github/scripts/strategy-matrix/` lists the configurations per event.

- No label: a draft pull request runs no build, and a pull request that is
  ready for review runs a small set of configurations.
- "Draft CI": a draft pull request runs the builds as if it were ready for
  review.
- "Ready to merge": the pull request runs the configurations the merge queue
  runs. See below for when to add this label.
- "Merge CI": the same configurations as "Ready to merge", for a pull request
  that is not ready to merge yet. It works on a draft as well, and it wins
  over "Ready to merge" when both are set.

### "Ready to merge"

A pull request should only have the "Ready to merge" label added when it
meets a few criteria:

1. It must have two approving reviews [as described
   above](#pull-requests). (Exception: PRs that are deemed "trivial"
   only need one approval.)
2. All CI checks must be complete and passed. (One-off failures may
   be acceptable if they are related to a known issue.)
3. The PR must have a [good commit message](#good-commit-messages).
   - If the PR started with a good commit message, and it doesn't
     need to be updated, the author can indicate that in a comment.
   - Any contributor, preferably the author, can leave a comment
     suggesting a commit message.
   - If the author squashes and rebases the code in preparation for
     merge, they should also ensure the commit message(s) are updated
     as well.
4. The PR branch must be up to date with the base branch (usually
   `develop`). This is usually accomplished by merging the base branch
   into the feature branch, but if the other criteria are met, the
   changes can be squashed and rebased on top of the base branch.
5. Finally, and most importantly, the author of the PR must
   positively indicate that the PR is ready to merge. That can be
   accomplished by adding the "Ready to merge" label if their role
   allows, or by leaving a comment to the effect that the PR is ready to
   merge.

Once the "Ready to merge" label is added, a maintainer may merge the PR
at any time, so don't use it lightly.

# Style guide

C++ coding guidelines live in [`docs/cpp/guidelines.md`](./docs/cpp/guidelines.md),
C++ formatting in [`docs/cpp/formatting.md`](./docs/cpp/formatting.md), and
`clang-tidy` in [`docs/cpp/clang-tidy.md`](./docs/cpp/clang-tidy.md).
This section covers the `pre-commit` hooks that enforce them.

## Pre-commit hooks

We use the [`pre-commit`](https://pre-commit.com/) framework to run the
formatting and linting tools that keep the codebase consistent. `pre-commit`
runs each tool configured in
[`.pre-commit-config.yaml`](./.pre-commit-config.yaml) in its own isolated
environment, so you don't need to install most of the individual tools
yourself. The version of each hook sourced from an external repository
(`clang-format`, `gersemi`, etc.) is pinned in that file, so running the hooks
locally uses exactly the same versions as CI. A few `local` hooks — most notably
`clang-tidy` and `cargo fmt` — run tools from your own environment; see
[Installing clang-tidy](./docs/cpp/clang-tidy.md#installing-clang-tidy) and
[Rust](./docs/build/environment.md#rust) for how to get those.

To get started, install `pre-commit` and enable the git hook scripts:

```bash
pip install pre-commit
pre-commit install
```

Once installed, the hooks run automatically on your staged files every time you
`git commit`. You can also run them on demand:

```bash
# Run all hooks against only the staged files
pre-commit run

# Run all hooks against every file in the repository
pre-commit run --all-files

# Run a single hook (e.g. clang-format) against all files
pre-commit run clang-format --all-files
```

The hooks configured in this repository include, among others:

- `clang-format` — C++/proto formatting (see [C++ formatting](./docs/cpp/formatting.md))
- `clang-tidy` — C++ static analysis (see [Clang-tidy](./docs/cpp/clang-tidy.md)); opt in with `TIDY=1`
- `fix-include-style`, `fix-pragma-once`, `check-doxygen-style` — C++ hygiene
- `gersemi` — CMake formatting
- `cargo fmt` — Rust formatting for the crates in `crates/`
- `prettier`, `black`, `shfmt` — formatting for JavaScript/JSON/Markdown, Python, and shell
- `cspell` — spell checking

The same hooks run in CI on every pull request, so running them locally before
you push helps you avoid CI failures.

## Telemetry span attribute naming

OpenTelemetry span attribute keys follow these rules so they stay consistent
across the code, the OTel collector, Tempo, Grafana dashboards, and docs. The
constants in the `*SpanNames.h` headers are the single source of truth; every
other layer must match them. A CI check enforces this end to end.

1. Per-span unique attribute: bare field name — allowed when the field is
   recorded by a single span/workflow, so the span name already supplies the
   domain (e.g. `command`, `local`, `version` on `rpc.command` / `tx.process`).
2. Shared attribute (same concept on more than one span): ONE key, reused
   verbatim on every span that records it — the span name tells the occurrences
   apart, so no per-emitter prefix is added. Pick the name by the field's
   meaning: a property of a domain object keeps that object's bare field name
   (`ledger_hash`, `ledger_seq`, `tx_hash`, `peer_id`, `full_validation`); a
   field already qualified by a sub-kind keeps that qualifier on every emitter
   (`proposal_trusted` on both `consensus.proposal.receive` and
   `peer.proposal.receive`; `validation_trusted` likewise). Define it once in
   the base `SpanNames.h` `namespace attr` block and re-export (`using`) it from
   each domain header, so all emitters share the exact string.
3. Collision qualifier: `<domain>_<field>` — only when a bare name would collide
   with a DIFFERENT concept in the shared spanmetrics label space, or with the
   OTel-reserved `status` key (e.g. `rpc_status`, `grpc_status`,
   `consensus_phase`, `consensus_round`). This disambiguates distinct concepts
   that share a word; it is NOT used to tag the same concept with the workflow
   that emitted it — that is rule 2 (one shared name).
4. Resource attribute: dotted `xrpl.<subsystem>.<field>` — reserved ONLY for
   process/network identity set once at startup (`xrpl.network.id`,
   `xrpl.network.type`). Never use the dotted `xrpl.` form for span attributes.
5. Span names use `<subsystem>[.<component>]` (dotted). Only attribute _keys_
   follow rules 1–4.

All attribute keys are `lower_snake_case` (lowercase letters, digits, and
underscores; each dot-separated segment of a resource key likewise). No
camelCase, uppercase, or spaces.

Standard OpenTelemetry semantic-convention keys keep their canonical dotted
form (e.g. `service.*` resource attributes, `http.*` span attributes); the
"no dotted form" rule above applies to xrpl-custom keys, not to OTel-standard
conventions.

Always reference the `*SpanNames.h` constants for attribute keys and span
names — never pass a string literal as a key or as a `span`/`childSpan` name
argument. (Attribute _values_ may be runtime data.)

These rules are enforced by `.github/scripts/otel-naming/check_otel_naming.py`,
run in CI on every pull request. The check derives the set of valid keys
directly from the `*SpanNames.h` constants and the resource attributes the code
registers, so there is no separate list to keep in sync. It cross-validates the
collector, Tempo, dashboards, and docs against those keys, and each rule runs
only when the file it needs is present — so it works whether telemetry changes
land in one pull request or several. Run it locally with:

```
python .github/scripts/otel-naming/check_otel_naming.py
```

### Naming a wrong form in prose (`otel-naming:allow-dotted`)

The doc rule (E) flags any dotted `` `xrpl.<domain>.<field>` `` key in the
telemetry docs, because a reader copies those keys straight into a TraceQL or
PromQL query. A doc that _teaches_ the convention, or records a rename, has to be
able to name the wrong form as a counter-example. That mention is opted out with
a marker naming exactly the keys the line is allowed to mention:

```markdown
Use `tx_hash`, not `xrpl.tx.hash`.
<!-- otel-naming:allow-dotted: xrpl.tx.hash -->
```

- The marker applies to **its own line only**, and exempts **only the keys it
  lists** (comma- and/or space-separated, backticks optional). A dotted key on a
  marked line that the marker does not name still fails, so an exemption cannot
  quietly widen when someone edits the line later.
- A marker with no key list exempts nothing and reports a warning; so does a
  marker naming a key the line no longer mentions (a stale exemption).
- Never use it to keep a real attribute table dotted. If the doc publishes a key
  an operator is meant to query, fix the key — the marker is for mentions, not
  for published attributes.

See [.github/scripts/otel-naming/README.md](.github/scripts/otel-naming/README.md)
for the full rule list.

## Telemetry metric naming

The metric-side counterpart of the span rules above. Metric instrument names and
metric label keys are duplicated across the emit site, the instrument
registration, the unit test, `expected_metrics.json`, the dashboard PromQL and
the runbook, so a rename touches six places and a typo in any one of them fails
silently at runtime — a metric that never appears, or a label that never joins.
The constants in the `*MetricNames.h` headers are the single source of truth for
the C++ layers; a CI check validates the layers that cannot reference a constant.

1. Instrument names are bare `lower_snake_case` with **no `xrpld_` prefix**.
   Nothing in the export path adds a prefix, so queries use the bare name.
2. A monotonic counter ends in `_total`, so `rate()` over it reads correctly and
   a reader can tell it from a gauge at a glance.
3. A duration carries its unit as the suffix — `_us`, `_ms` or `_seconds`. The
   instruments these rules cover set no OTel `unit`, so the name is the only
   place the unit shows.
4. A gauge that snapshots current state takes no suffix (`jobq_saturation`,
   `sync_state`), and never `_total`.
5. Label keys are `lower_snake_case` and must have **bounded** cardinality. A
   multi-series gauge discriminates its readings with the `metric` label rather
   than minting one instrument per reading.
6. Label **values** are declared as constants only when the code picks them from
   a fixed set (`namespace lval`). A value derived from runtime data — a peer
   address, a ledger hash — must never become a label on a metric.

Always reference the `*MetricNames.h` constants for instrument names and label
keys — never pass a string literal. (Label _values_ may be runtime data.) Note
that these headers use `constexpr char[]`, not the `makeStr`/`StaticStr` DSL the
`*SpanNames.h` headers use: the OTel C++ API takes `nostd::string_view`, which
constructs from `char const*` but has no constructor from `std::string_view`, so
`StaticStr` does not compile in an instrument-name or label-key position.

Enforcement is by the same script as the span rules, whose metric rules are:

- **I** — no string literal as an instrument name or label key at an emit site
  (the mirror of Rule F). Scoped by metric _family_ (the first underscore
  segment) so conversion can proceed subsystem by subsystem: declaring a
  constant opts that family in. An unconverted family is reported as a
  non-fatal **L** warning, keeping the remaining work visible.
- **J** — the suffix conventions above. The instrument _kind_ is read from the
  emit site, not guessed from the name, so a multi-series gauge whose units live
  in its label values is not mistaken for a mis-suffixed duration. A name created
  through two different factories is reported as a kind conflict rather than a
  suffix complaint, because no suffix can be correct for both.
- **K** — every metric named in `docker/telemetry/workload/expected_metrics.json`
  resolves to a declared constant. This is the check that catches a metric
  renamed in code while the workload validator still asserts the old name.
  Groups whose names come from a different emit path (`statsd_gauges`,
  `statsd_counters` from `beast::insight`, and collector-derived `spanmetrics`)
  are out of scope by design.

## Adding a new OTel metric

See `include/xrpl/telemetry/MetricMacros.h` for the call-site macros covering every
OTel instrument kind (Counter, UpDownCounter, Histogram, Gauge, and their
Observable/async counterparts), `src/xrpld/telemetry/MetricNames.h` for the name
and label constants to reference (and the rules above), and the "Adding a New
Metric" section in [docs/telemetry-runbook.md](docs/telemetry-runbook.md) for the
walkthrough and a need-to-macro lookup table.

## Unit Tests

To execute all unit tests:

`xrpld --unittest --unittest-jobs=<number of cores>`

(Note: Using multiple cores on a Mac M1 can cause spurious test failures. The
cause is still under investigation. If you observe this problem, try specifying fewer jobs.)

To run a specific set of test suites:

```
xrpld --unittest TestSuiteName
```

Note: In this example, all tests with prefix `TestSuiteName` will be run, so if
`TestSuiteName1` and `TestSuiteName2` both exist, then both tests will run.
Alternatively, if the unit test name finds an exact match, it will stop
doing partial matches, i.e. if a unit test with a title of `TestSuiteName`
exists, then no other unit test will be executed, apart from `TestSuiteName`.

# Maintainers

Maintainers are ecosystem participants with elevated access to the repository.
They are able to push new code, make decisions on when a release should be
made, etc.

## Adding and removing

New maintainers can be proposed by two existing maintainers, subject to a vote
by a quorum of the existing maintainers.
A minimum of 50% support and a 50% participation is required.
In the event of a tie vote, the addition of the new maintainer will be
rejected.

Existing maintainers can resign, or be subject to a vote for removal at the
behest of two existing maintainers.
A minimum of 60% agreement and 50% participation are required.
The XRP Ledger Foundation will have the ability, for cause, to remove an
existing maintainer without a vote.

## Current Maintainers

Maintainers are users with maintain or admin access to the repo.

- [bthomee](https://github.com/bthomee) (Ripple)
- [intelliot](https://github.com/intelliot) (Ripple)
- [JoelKatz](https://github.com/JoelKatz) (Ripple)
- [legleux](https://github.com/legleux) (Ripple)
- [mankins](https://github.com/mankins) (XRP Ledger Foundation)
- [WietseWind](https://github.com/WietseWind) (XRPL Labs + XRP Ledger Foundation)
- [ximinez](https://github.com/ximinez) (Ripple)

## Current Code Reviewers

Code Reviewers are developers who have the ability to review, approve, and
in some cases merge source code changes.

- [a1q123456](https://github.com/a1q123456) (Ripple)
- [Bronek](https://github.com/Bronek) (Ripple)
- [bthomee](https://github.com/bthomee) (Ripple)
- [ckeshava](https://github.com/ckeshava) (Ripple)
- [dangell7](https://github.com/dangell7) (XRPL Labs)
- [godexsoft](https://github.com/godexsoft) (Ripple)
- [gregtatcam](https://github.com/gregtatcam) (Ripple)
- [kuznetsss](https://github.com/kuznetsss) (Ripple)
- [lmaisons](https://github.com/lmaisons) (Ripple)
- [mathbunnyru](https://github.com/mathbunnyru) (Ripple)
- [mvadari](https://github.com/mvadari) (Ripple)
- [oleks-rip](https://github.com/oleks-rip) (Ripple)
- [PeterChen13579](https://github.com/PeterChen13579) (Ripple)
- [pwang200](https://github.com/pwang200) (Ripple)
- [q73zhao](https://github.com/q73zhao) (Ripple)
- [shawnxie999](https://github.com/shawnxie999) (Ripple)
- [Tapanito](https://github.com/Tapanito) (Ripple)
- [ximinez](https://github.com/ximinez) (Ripple)

Developers not on this list are able and encouraged to submit feedback
on pending code changes (open pull requests).

## Instructions for maintainers

These instructions assume you have your git upstream remotes configured
to avoid accidental pushes to the main repo, and a remote group
specifying both of them. e.g.

```
$ git remote -v | grep upstream
upstream        https://github.com/XRPLF/rippled.git (fetch)
upstream        https://github.com/XRPLF/rippled.git (push)
upstream-push   git@github.com:XRPLF/rippled.git (fetch)
upstream-push   git@github.com:XRPLF/rippled.git (push)

$ git config remotes.upstreams
upstream upstream-push
```

You can use the [setup-upstreams] script to set this up.

It also assumes you have a default gpg signing key set up in git. e.g.

```
$ git config user.signingkey
968479A1AFF927E37D1A566BB5690EEEBB952194
# (This is github's key. Use your own.)
```

### When and how to merge pull requests

The maintainer should double-check that the PR has met all the
necessary criteria, and can request additional information from the
owner, or additional reviews, and can always feel free to remove the
"Ready to merge" label if appropriate. The maintainer has final say on
whether a PR gets merged, and are encouraged to communicate and issues
or concerns to other maintainers.

#### Most pull requests: "Squash and merge"

Most pull requests don't need special handling, and can simply be
merged using the "Squash and merge" button on the Github UI. Update
the suggested commit message, or modify it as needed.

#### Slightly more complicated pull requests

Some pull requests need to be pushed to their base branch (usually `develop`)
as more than one commit.
A PR author may _request_ to merge as separate commits. They
must _justify_ why separate commits are needed, and _specify_ how they
would like the commits to be merged. If you disagree with the author,
discuss it with them directly.

If the process is reasonable, follow it. The simplest option is to do a
fast forward only merge (`--ff-only`) on the command line
and push to the base branch.

Some examples of when separate commits are worthwhile are:

1. PRs where source files are reorganized in multiple steps.
2. PRs where the commits are mostly independent and _could_ be separate
   PRs, but are pulled together into one PR under a commit theme or
   issue.
3. PRs that are complicated enough that `git bisect` would not be much
   help if it determined this PR introduced a problem.

Either way, check that:

- The commits are based on the current tip of the base branch.
- The commits are clean:
  No merge commits (except when merging a release, see [RELEASING.md](./RELEASING.md)),
  no "[FOLD]" or "fixup!" messages.
- All commits are signed. If the commits are not signed by the author, use
  `git commit --amend -S` to sign them yourself.
- At least one (but preferably all) of the commits has the PR number
  in the commit message.

The "Create a merge commit" and "Rebase and merge" options should be
disabled in the Github UI, but if you ever find them available **Do not
use them!**

### Releases

Releases, release branches, and merging releases back into `develop`
are described in [RELEASING.md](./RELEASING.md).

[contrib]: https://docs.github.com/en/get-started/quickstart/contributing-to-projects
[squash]: https://docs.github.com/en/pull-requests/collaborating-with-pull-requests/incorporating-changes-from-a-pull-request/about-pull-request-merges#squash-and-merge-your-commits
[forking]: https://github.com/XRPLF/rippled/fork
[xrpld]: https://github.com/XRPLF/rippled
[signing]: https://docs.github.com/en/authentication/managing-commit-signature-verification/about-commit-signature-verification
[setup-upstreams]: ./bin/git/setup-upstreams.sh
