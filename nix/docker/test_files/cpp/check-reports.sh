#!/bin/bash
# Check that each sanitizer report names its function and source line. The
# programs keep their Nix loader, so they run only where the Nix store is.

set -eo pipefail

src_dir="${1:?usage: $0 <src_dir>}"

bin_dir="$(mktemp -d)"

# The function of each program that its sanitizer report must name. The clang
# runtimes need llvm-symbolizer for it, except TSan, which can use addr2line.
declare -A frame=(
    [asan]="read_after_free(int volatile*, unsigned long)"
    [tsan]="increment()"
    [ubsan]="main"
    [msan]="(anonymous namespace)::isPositive(int const volatile*, unsigned long)"
)

declare -A sanitize=(
    [asan]="address"
    [tsan]="thread"
    [ubsan]="undefined"
    [msan]="memory"
)

# Compile and run a program, and verify that its report has the expected frame.
# Usage: check <compiler> <name>
function check() {
    local compiler="${1}"
    local name="${2}"

    local src="${src_dir}/${name}.cpp"
    local binary="${bin_dir}/${name}-${compiler}"
    local expected=" ${frame[${name}]} ${src}:"

    echo "=== Checking that the ${name} report of ${compiler} has '${expected}' ==="
    "${compiler}" -std=c++23 -O1 -g -pthread "-fsanitize=${sanitize[${name}]}" "${src}" -o "${binary}"
    local report
    # UBSan prints a stack trace only on request.
    report="$(UBSAN_OPTIONS=print_stacktrace=1 "${binary}" 2>&1 || true)"
    echo "${report}"
    if [[ "${report}" != *"${expected}"[0-9]* ]]; then
        echo "ERROR: no '${expected}<line>' in the ${name} report of ${compiler}" >&2
        exit 1
    fi
}

for compiler in g++ clang++ msan-clang++; do
    names=(asan tsan ubsan)
    # msan-clang++ is the clang++ that uses the MSan-instrumented libc++.
    if [ "${compiler}" = "msan-clang++" ]; then
        names=(msan)
    fi

    for name in "${names[@]}"; do
        check "${compiler}" "${name}"
    done
done

echo "=== All reports name their function and source line ==="
