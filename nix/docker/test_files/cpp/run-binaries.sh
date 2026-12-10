#!/bin/bash
# cspell:words seccomp
# Run pre-compiled sanitizer binaries and confirm each emits its expected diagnostic.
# Binaries must already exist in <bins_dir> with the layout:
# <name>-<compiler>, for each name and compiler of the loop below.

set -eo pipefail

bins_dir="${1:?usage: $0 <bins_dir>}"

failed_binaries=()

# Run a binary and verify its exit code and output. Each line of
# <expected_output> must be in the output.
# Usage: run <binary> <expected_output> <expected_rc>
function run() {
    local binary="${1}"
    local expected_output="${2}"
    local expected_rc="${3}"

    local out_file
    out_file="$(mktemp)"

    echo "=== Run ${binary} ==="
    set +e
    "${binary}" >"${out_file}" 2>&1
    local rc=$?
    set -e

    cat "${out_file}"

    local failed=0
    if [ "${expected_rc}" = "nonzero" ]; then
        if [ "${rc}" -eq 0 ]; then
            echo "ERROR: expected non-zero exit code from ${binary}, got ${rc}" >&2
            failed=1
        fi
    elif [ "${rc}" -ne "${expected_rc}" ]; then
        echo "ERROR: expected exit code ${expected_rc} from ${binary}, got ${rc}" >&2
        failed=1
    fi

    local expected
    while IFS= read -r expected; do
        if grep -q "${expected}" "${out_file}"; then
            echo "OK: '${expected}' detected"
        else
            echo "ERROR: expected '${expected}' from ${binary}" >&2
            failed=1
        fi
    done <<<"${expected_output}"

    if [ "${failed}" -ne 0 ]; then
        failed_binaries+=("${binary}")
    fi
}

declare -A expect_output=(
    [regular]="Hello from main thread"

    [asan]="heap-use-after-free"
    [tsan]="data race"
    [ubsan]="signed integer overflow"
    [ubsan_suppressions]="Suppressed overflow"
    # The first line is kLibraryUsePassed of msan.cpp. A false report in the
    # libc++ part stops the binary before it prints that line.
    [msan]=$'libc++ use passed\nuse-of-uninitialized-value'
)

declare -A expect_rc=(
    [regular]=0

    [asan]=nonzero
    [tsan]=nonzero
    [ubsan]=nonzero
    [ubsan_suppressions]=0
    [msan]=nonzero
)

for compiler in g++ clang++ msan-clang++; do
    names=(regular asan tsan ubsan ubsan_suppressions)
    # msan-clang++ is the clang++ that uses the MSan-instrumented libc++.
    if [ "${compiler}" = "msan-clang++" ]; then
        names=(msan)
    fi

    for name in "${names[@]}"; do
        binary="${bins_dir}/${name}-${compiler}"

        if [ "${name}" = "tsan" ] && [ "${compiler}" = "g++" ] &&
            grep -qi 'debian' /etc/os-release 2>/dev/null &&
            [ "$(uname -m)" = "aarch64" ]; then
            echo "=== Skipping ${binary} (tsan-g++ unsupported on Debian ARM64) ==="
            echo "    NOTE: to enable it, add --security-opt seccomp=unconfined to your docker run command"
            continue
        fi

        run "${binary}" "${expect_output[${name}]}" "${expect_rc[${name}]}"
    done
done

if [ "${#failed_binaries[@]}" -gt 0 ]; then
    echo "ERROR: the following binaries failed:" >&2
    printf '  %s\n' "${failed_binaries[@]}" >&2
    exit 1
fi
