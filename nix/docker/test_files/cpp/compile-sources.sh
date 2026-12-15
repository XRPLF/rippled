#!/bin/bash
# Compile all C++ test binaries during the Docker image build.
# Each binary has the target system's ELF PT_INTERP (dynamic-linker path)
# baked in so it can run on the (potentially minimal) final BASE_IMAGE.

set -eo pipefail

src_dir="${1:?usage: $0 <src_dir> <dst_dir>}"
dst_dir="${2:?usage: $0 <src_dir> <dst_dir>}"

loader="$(/usr/local/bin/default-loader-path.sh)"

mkdir -p "${dst_dir}"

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

# The clang runtimes name a source line only with llvm-symbolizer. The program keeps
# its Nix loader, so that it runs in this stage.
echo "=== Checking that a clang ASan report names its source lines ==="
symbolized="$(mktemp)"
clang++ -std=c++23 -O1 -g -pthread -fsanitize=address "${src_dir}/asan.cpp" -o "${symbolized}"
report="$("${symbolized}" 2>&1 || true)"
echo "${report}"
[[ "${report}" =~ asan\.cpp:[0-9] ]]

echo "=== All binaries compiled ==="

ls -la "${dst_dir}"
