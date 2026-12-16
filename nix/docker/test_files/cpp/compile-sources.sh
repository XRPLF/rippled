#!/bin/bash
# Compile all C++ test binaries during the Docker image build.
# Each binary has the target system's ELF PT_INTERP (dynamic-linker path)
# baked in so it can run on the (potentially minimal) final BASE_IMAGE.

set -eo pipefail

src_dir="${1:?usage: $0 <src_dir> <dst_dir>}"
dst_dir="${2:?usage: $0 <src_dir> <dst_dir>}"

loader="$(/usr/local/bin/default-loader-path.sh)"

mkdir -p "${dst_dir}"

# Run a program and verify that its sanitizer report has <expected> before a line number.
# Usage: check_report <binary> <expected>
function check_report() {
    local binary="${1}"
    local expected="${2}"

    echo "=== Checking that the report of ${binary} has '${expected}' ==="
    local report
    # UBSan prints a stack trace only on request.
    report="$(UBSAN_OPTIONS=print_stacktrace=1 "${binary}" 2>&1 || true)"
    echo "${report}"
    if [[ "${report}" != *"${expected}"[0-9]* ]]; then
        echo "ERROR: no '${expected}<line>' in the report of ${binary}" >&2
        exit 1
    fi
}

# Usage: compile <compiler> <name> [<flag>...]
function compile() {
    local compiler="${1}"
    local name="${2}"
    local extra_flags=("${@:3}")

    local src="${src_dir}/${name}.cpp"
    local binary="${dst_dir}/${name}-${compiler}"

    echo "=== Compiling ${name} with ${compiler} ==="
    # Always statically link libstdc++ so the test binary does not depend on
    # the host's libstdc++.so.6 version.
    local compile_cmd=(
        "${compiler}" -std=c++23 -O1 -g
        -pthread
        -static-libstdc++
        "${extra_flags[@]}"
        "${src}" -o "${binary}"
    )
    echo "Compile cmd: ${compile_cmd[*]}"
    "${compile_cmd[@]}"

    # The program still has its Nix loader, so it runs in this stage.
    if [ -n "${frame[${name}]}" ]; then
        check_report "${binary}" " ${frame[${name}]} ${src}:"
    fi

    echo "=== Patching ${binary} to use ${loader} as PT_INTERP ==="
    local patch_cmd=(patchelf --set-interpreter "${loader}" --remove-rpath "${binary}")
    echo "Patch cmd: ${patch_cmd[*]}"
    "${patch_cmd[@]}"
}

# The flags of each program, as words that whitespace separates.
declare -A sanitize=(
    [regular]=""

    [asan]="-fsanitize=address"
    [tsan]="-fsanitize=thread"
    [ubsan]="-fsanitize=undefined -fno-sanitize-recover=all"
    # Suppressions only apply to recoverable checks.
    [ubsan_suppressions]="-fsanitize=undefined"
    [msan]="-fsanitize=memory -fsanitize-memory-track-origins=2"
)

# The function of each program that its sanitizer report must name. The clang
# runtimes need llvm-symbolizer for it, except TSan, which can use addr2line.
declare -A frame=(
    [asan]="read_after_free(int volatile*, unsigned long)"
    [tsan]="increment()"
    [ubsan]="main"
    [msan]="(anonymous namespace)::isPositive(int const volatile*, unsigned long)"
)

for compiler in g++ clang++ msan-clang++; do
    names=(regular asan tsan ubsan ubsan_suppressions)
    # msan-clang++ is the clang++ that uses the MSan-instrumented libc++.
    if [ "${compiler}" = "msan-clang++" ]; then
        names=(msan)
    fi

    for name in "${names[@]}"; do
        read -r -a flags <<<"${sanitize[${name}]}"
        # Link the runtime statically, as xrpld does; clang does it by default.
        # A name's part before any '_' is its sanitizer.
        if [ "${compiler}" = "g++" ] && [ "${#flags[@]}" -gt 0 ]; then
            flags+=("-static-lib${name%%_*}")
        fi
        compile "${compiler}" "${name}" "${flags[@]}"
    done
done

# b2 builds Boost with a target that has no vendor.
arch="$(uname -m)"
target="${arch/aarch64/arm64}-pc-linux"
echo "=== Linking with msan-clang++ and --target=${target} ==="
msan-clang++ --target="${target}" -std=c++23 -pthread -fsanitize=memory -fPIC -pie \
    "${src_dir}/regular.cpp" -o "$(mktemp)"

echo "=== All binaries compiled ==="

ls -la "${dst_dir}"
