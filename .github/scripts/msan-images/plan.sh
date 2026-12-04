#!/bin/bash
# Plan the MSan images for build-nix-msan-images.yml: which ones to build, from
# which commit, and whether to push them. Prints key=value lines for
# ${GITHUB_OUTPUT}, and logs to standard error.
#
# The MSan image on the plain images tagged T is built from the commit T names,
# so libc++ and the image's clang come from the same nix files. linux.json's
# enabled `memory` configs decide which images are built (see generate.py
# --msan-images), and an image that exists is not built again.
#
# Environment:
#   EVENT                github.event_name.
#   REF                  github.ref.
#   GITHUB_REPOSITORY    owner/repo, to read commits through the GitHub API.
#   RUN_HEAD_SHA         workflow_run: the commit whose plain images were built.
#   INPUT_IMAGE_TAG      workflow_dispatch: the tag to build on, or empty.
#   PR_HEAD_SHA          pull_request: the head commit of the pull request.
#   MSAN_IMAGE_CHANGED   pull_request: "true" if it edits the MSan image.

set -euo pipefail

generate="$(dirname "$0")/../strategy-matrix/generate.py"
# The branch whose runs push images.
push_ref="refs/heads/develop"

function log() {
    echo "$*" >&2
}

function image_exists() {
    docker buildx imagetools inspect "$1" >/dev/null 2>&1
}

# lists_platform <multi-arch tag> <platform>: whether the tag has an image for
# the platform, such as "linux/amd64". A failed merge leaves the arch's own tag
# without this.
function lists_platform() {
    local index
    index="$(docker buildx imagetools inspect --raw "$1" 2>/dev/null)" || return 1
    jq -e --arg os "${2%%/*}" --arg arch "${2#*/}" \
        'any(.manifests[]?; .platform.os == $os and .platform.architecture == $arch)' \
        <<<"${index}" >/dev/null
}

function full_commit() {
    gh api "repos/${GITHUB_REPOSITORY}/commits/$1" --jq .sha
}

function file_at() {
    gh api -H "Accept: application/vnd.github.raw+json" \
        "repos/${GITHUB_REPOSITORY}/contents/$2?ref=$1"
}

function field() {
    sed -n "s/^$1=//p" <<<"${plan}"
}

args=(--msan-images)
force=false
push=false
case "${EVENT}" in
    workflow_run)
        args+=(--commit "${RUN_HEAD_SHA}")
        push=true
        ;;
    push)
        push=true
        ;;
    workflow_dispatch)
        force=true
        if [ -n "${INPUT_IMAGE_TAG:-}" ]; then
            args+=(--image-tag "${INPUT_IMAGE_TAG}")
        fi
        if [ "${REF}" = "${push_ref}" ]; then
            push=true
        fi
        ;;
    pull_request) ;;
    *)
        log "::error::Unexpected event ${EVENT}."
        exit 1
        ;;
esac

plan="$("${generate}" "${args[@]}")"
image_tag="$(field image_tag)"
commit="$(full_commit "$(field commit)")"

# A pull request that edits the MSan image builds it from its own head, to
# check the edit, even while the images are paused. That is only meaningful
# with the flake.lock of commit T: the image's clang comes from there. The
# image's version check catches any other way the two toolchains differ.
if [ "${EVENT}" = "pull_request" ] && [ "${MSAN_IMAGE_CHANGED:-}" = "true" ]; then
    # Assigned first, so a failed read stops the script.
    head_lock="$(file_at "${PR_HEAD_SHA}" flake.lock)"
    tag_lock="$(file_at "${commit}" flake.lock)"
    if [ "${head_lock}" = "${tag_lock}" ]; then
        commit="${PR_HEAD_SHA}"
        force=true
    else
        log "::warning::This pull request edits the MSan image, but its flake.lock is not that of ${commit}, which ${image_tag} names. So its libc++ would not be of the image's clang, and the edit is not built before it merges."
    fi
fi
if [ "${force}" = "true" ]; then
    plan="$("${generate}" "${args[@]}" --force)"
fi
log "${plan}"

# An image needs its plain image. One that exists is not built again, unless
# forced: it has the tag of its arch, and its multi-arch tag lists that arch.
# Read the entries first: a failure inside `< <(...)` would not stop the script.
entries="$(field matrix | jq -c '.include[]')"
images='[]'
build='[]'
while read -r entry; do
    [ -n "${entry}" ] || continue
    base_image="$(jq -r .base_image <<<"${entry}")"
    image="$(jq -r .image <<<"${entry}")"
    arch_image="$(jq -r .arch_image <<<"${entry}")"
    platform="$(jq -r .platform <<<"${entry}")"
    if ! image_exists "${base_image}"; then
        log "::warning::No plain image ${base_image}, so no ${arch_image}."
        continue
    fi
    images="$(jq -c --argjson entry "${entry}" '. + [$entry]' <<<"${images}")"
    if [ "${force}" != "true" ] && image_exists "${arch_image}" &&
        lists_platform "${image}" "${platform}"; then
        log "Exists, so not built again: ${arch_image}"
        continue
    fi
    build="$(jq -c --argjson entry "${entry}" '. + [$entry]' <<<"${build}")"
done <<<"${entries}"

count="$(jq length <<<"${build}")"
log "Building ${count} image(s) from ${commit}, pushing: ${push}"

echo "image_tag=${image_tag}"
echo "commit=${commit}"
echo "count=${count}"
# What to build, and every image it merges into a multi-arch tag.
echo "matrix=$(jq -c '{include: .}' <<<"${build}")"
echo "images=${images}"
echo "push=${push}"
