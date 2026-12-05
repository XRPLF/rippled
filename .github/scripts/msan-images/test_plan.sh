#!/bin/bash
# Tests for plan.sh. Run directly; needs bash, jq and python3.
#
# Each test runs plan.sh with stub `gh` and `docker` on PATH, and with a copy of
# the generator whose linux.json is the real one plus the test's configs. The
# stubs answer from environment variables:
#   STUB_EXISTING        the image refs that exist, one per line.
#   STUB_PLATFORMS       the platforms every existing multi-arch tag lists.
#   STUB_PR_LOCK         the flake.lock of PR_HEAD_SHA. Every other commit's is
#                        TAG_LOCK.
#   STUB_CONTENTS_FAIL   if set, every file read through the API fails.

set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
real_linux_json="${here}/../strategy-matrix/linux.json"

work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT
mkdir -p "${work}/scripts" "${work}/bin"
cp -R "${here}" "${work}/scripts/msan-images"
cp -R "${here}/../strategy-matrix" "${work}/scripts/strategy-matrix"

cat >"${work}/bin/gh" <<'EOF'
#!/bin/bash
# api repos/<repo>/commits/<prefix> --jq .sha: the prefix, padded to a hash.
# api -H <accept> repos/<repo>/contents/<path>?ref=<commit>: a flake.lock.
case "$*" in
    *"/commits/"*)
        args="$*"
        prefix="${args##*/commits/}"
        prefix="${prefix%% *}"
        printf '%s%040d\n' "${prefix}" 0 | cut -c1-40
        ;;
    *"/contents/"*)
        [ -z "${STUB_CONTENTS_FAIL:-}" ] || exit 1
        if [[ "$*" == *"ref=${PR_HEAD_SHA:-none}"* ]]; then
            echo "${STUB_PR_LOCK}"
        else
            echo "TAG_LOCK"
        fi
        ;;
    *) exit 2 ;;
esac
EOF
cat >"${work}/bin/docker" <<'EOF'
#!/bin/bash
# buildx imagetools inspect [--raw] <ref>
ref="${*: -1}"
grep -qxF -- "${ref}" <<<"${STUB_EXISTING:-}" || exit 1
if [[ " $* " == *" --raw "* ]]; then
    manifests="$(for p in ${STUB_PLATFORMS:-}; do
        jq -n --arg os "${p%%/*}" --arg arch "${p#*/}" '{platform: {os: $os, architecture: $arch}}'
    done | jq -s .)"
    jq -n --argjson manifests "${manifests}" '{manifests: $manifests}'
fi
EOF
chmod +x "${work}/bin/gh" "${work}/bin/docker"

# linux.json's build image for ubuntu, and the MSan image on it.
base="$(jq -r '.image.build | sub("[{]distro[}]"; "ubuntu")' "${real_linux_json}")"
repository="${base%:*}"
tag="${base##*:}"
image="${repository}-msan:${tag}"
pr_head="abcdef0123456789abcdef0123456789abcdef01"
run_head="0123456789abcdef0123456789abcdef01234567"
msan_config='{"compiler": ["clang"], "build_type": ["Debug"], "arch": ["amd64"],
    "events": ["schedule", "workflow_dispatch"], "sanitizers": ["memory"]}'

# use_configs <json array>: the real linux.json without its memory configs,
# so the tests do not depend on them, plus these ubuntu configs.
function use_configs() {
    jq --argjson extra "$1" '
        .configs |= map_values(map(select((.sanitizers // []) | any(. == "memory") | not)))
        | .configs.ubuntu += $extra' "${real_linux_json}" \
        >"${work}/scripts/strategy-matrix/linux.json"
}

# plan <VAR=value>...: run plan.sh, leaving its output in ${out}, its log in
# ${log} and its exit code in ${rc}.
function plan() {
    set +e
    out="$(env -i PATH="${work}/bin:${PATH}" GITHUB_REPOSITORY=o/r REF=refs/pull/1/merge \
        "$@" "${work}/scripts/msan-images/plan.sh" 2>"${work}/log")"
    rc=$?
    set -e
    log="$(cat "${work}/log")"
}

# stopped_with <message>: "stopped" if plan.sh failed and logged <message>
# without printing a plan.
function stopped_with() {
    if [ "${rc}" -ne 0 ] && [ -z "${out}" ] && grep -qF -- "$1" <<<"${log}"; then
        echo stopped
    fi
}

function field() {
    sed -n "s/^$1=//p" <<<"${out}"
}

function built() {
    field matrix | jq -r '[.include[].arch_image] | join(" ")'
}

function merged() {
    field images | jq -r '[.[].arch_image] | join(" ")'
}

failed=0
total=0

# expect <test name> <actual> <expected>
function expect() {
    total=$((total + 1))
    if [ "$2" = "$3" ]; then
        echo "PASS $1"
    else
        failed=$((failed + 1))
        echo "FAIL $1: got '$2', expected '$3'"
    fi
}

# --- the pause switch ----------------------------------------------------------

use_configs '[]'
plan EVENT=push STUB_EXISTING="${base}"
expect "no memory config builds nothing" "$(field count)" 0

use_configs "[$(jq '. + {disabled: "paused"}' <<<"${msan_config}")]"
plan EVENT=push STUB_EXISTING="${base}"
expect "a disabled memory config builds nothing" "$(field count)" 0

use_configs "[${msan_config}]"
plan EVENT=push STUB_EXISTING="${base}"
expect "a missing image is built" "$(built)" "${image}-amd64"
expect "a push pushes" "$(field push)" true
expect "it builds from the commit the tag names" "$(field commit)" \
    "$(printf '%s%040d' "${tag#sha-}" 0 | cut -c1-40)"

# --- what exists ----------------------------------------------------------------

plan EVENT=push STUB_EXISTING="$(printf '%s\n' "${base}" "${image}" "${image}-amd64")" \
    STUB_PLATFORMS="linux/amd64"
expect "a complete image is not built again" "$(field count)" 0

plan EVENT=push STUB_EXISTING="$(printf '%s\n' "${base}" "${image}" "${image}-amd64")" \
    STUB_PLATFORMS=""
expect "an arch the shared tag lacks is built again" "$(built)" "${image}-amd64"

# A later merge needs every arch's own tag.
plan EVENT=push STUB_EXISTING="$(printf '%s\n' "${base}" "${image}")" STUB_PLATFORMS="linux/amd64"
expect "an arch without its own tag is built again" "$(built)" "${image}-amd64"

use_configs "[$(jq '.arch = ["amd64", "arm64"]' <<<"${msan_config}")]"
plan EVENT=push STUB_EXISTING="$(printf '%s\n' "${base}" "${image}" "${image}-amd64")" \
    STUB_PLATFORMS="linux/amd64"
expect "an arch added later is built" "$(built)" "${image}-arm64"
expect "the merge takes every arch" "$(merged)" "${image}-amd64 ${image}-arm64"

plan EVENT=push STUB_EXISTING="$(printf '%s\n' "${base}" "${image}" "${image}-amd64" "${image}-arm64")" \
    STUB_PLATFORMS="linux/amd64"
expect "the shared tag must list the same arch" "$(built)" "${image}-arm64"

use_configs "[${msan_config}]"
plan EVENT=push STUB_EXISTING=""
expect "no plain image, no MSan image" "$(field count)" 0

# --- pull requests --------------------------------------------------------------

use_configs '[]'
plan EVENT=pull_request MSAN_IMAGE_CHANGED=true PR_HEAD_SHA="${pr_head}" \
    STUB_PR_LOCK=TAG_LOCK STUB_EXISTING="$(printf '%s\n' "${base}" "${image}" "${image}-amd64")" \
    STUB_PLATFORMS="linux/amd64"
expect "an edit with the tag's lock builds from the head" "$(field commit)" "${pr_head}"
expect "it builds even while paused and when the image exists" "$(built)" "${image}-amd64"
expect "a pull request does not push" "$(field push)" false

plan EVENT=pull_request MSAN_IMAGE_CHANGED=true PR_HEAD_SHA="${pr_head}" \
    STUB_PR_LOCK=OTHER_LOCK STUB_EXISTING="${base}"
expect "an edit with another lock builds nothing" "$(field count)" 0

plan EVENT=pull_request MSAN_IMAGE_CHANGED=true PR_HEAD_SHA="${pr_head}" \
    STUB_CONTENTS_FAIL=1 STUB_EXISTING="${base}"
# The stub fails without a message, so only the empty plan shows the stop.
expect "a failed lock read stops the plan" "$(stopped_with "")" stopped

# --- other events ---------------------------------------------------------------

use_configs "[${msan_config}]"
plan EVENT=workflow_run RUN_HEAD_SHA="${run_head}" \
    STUB_EXISTING="${repository}:sha-${run_head:0:7}"
expect "workflow_run takes the tag of its commit" "$(field image_tag)" "sha-${run_head:0:7}"
expect "workflow_run pushes" "$(field push)" true

use_configs '[]'
plan EVENT=workflow_dispatch REF=refs/heads/develop STUB_EXISTING="${base}"
expect "a dispatch builds the default image" "$(built)" "${image}-amd64"
expect "a dispatch on develop pushes" "$(field push)" true

plan EVENT=workflow_dispatch REF=refs/heads/other STUB_EXISTING="${base}"
expect "a dispatch elsewhere does not push" "$(field push)" false

plan EVENT=workflow_dispatch REF=refs/heads/develop INPUT_IMAGE_TAG=latest
expect "a tag that names no commit stops the plan" \
    "$(stopped_with "image tag 'latest' does not name a commit.")" stopped

plan EVENT=schedule
expect "an unknown event stops the plan" "$(stopped_with "::error::Unexpected event schedule.")" stopped

echo
echo "$((total - failed))/${total} passed"
[ "${failed}" -eq 0 ]
