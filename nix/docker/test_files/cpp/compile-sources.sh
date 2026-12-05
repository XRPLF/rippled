#!/bin/bash
# Compile all C++ test binaries during the Docker image build.
# Each binary has the target system's ELF PT_INTERP (dynamic-linker path)
# baked in so it can run on the (potentially minimal) final BASE_IMAGE.

set -eo pipefail

src_dir="${1:?usage: $0 <src_dir> <dst_dir>}"
dst_dir="${2:?usage: $0 <src_dir> <dst_dir>}"

loader="$(/usr/local/bin/default-loader-path.sh)"

# The install prefix of the MemorySanitizer-instrumented libc++.
msan_libcxx_dir="${MSAN_LIBCXX_DIR:?MSAN_LIBCXX_DIR is not set}"

mkdir -p "${dst_dir}"

function compile() {
    local compiler="${1}"
    local name="${2}"
    local san_flag="${3:-}"

    local src="${src_dir}/${name}.cpp"
    local binary="${dst_dir}/${name}-${compiler}"

    echo "=== Compiling ${name} with ${compiler} ==="
    # Always statically link the C++ library so the test binary does not
    # depend on the host's libstdc++.so.6 version.
    local compile_cmd="${compiler} -std=c++23 -O1 -g \
        -pthread \
        -static-libstdc++ \
        ${san_flag} \
        ${src} -o ${binary}"
    echo "Compile cmd: ${compile_cmd}"
    eval "${compile_cmd}"

    echo "=== Patching ${binary} to use ${loader} as PT_INTERP ==="
    local patch_cmd="patchelf --set-interpreter ${loader} --remove-rpath ${binary}"
    echo "Patch cmd: ${patch_cmd}"
    eval "${patch_cmd}"
}

declare -A sanitize=(
    [regular]=""

    [asan]="-fsanitize=address"
    [tsan]="-fsanitize=thread"
    [ubsan]="-fsanitize=undefined -fno-sanitize-recover=all"

    # The flags of a SANITIZERS=memory build, which replaces libstdc++ with the
    # instrumented libc++. -nostdinc++ also makes the Nix clang wrapper drop
    # its libstdc++ include paths.
    [msan]="-fsanitize=memory -fsanitize-memory-track-origins=2 \
        -stdlib=libc++ -nostdinc++ -isystem ${msan_libcxx_dir}/include/c++/v1 \
        -L${msan_libcxx_dir}/lib"
)

for name in regular asan tsan ubsan; do
    san_flag="${sanitize[${name}]}"
    for compiler in g++ clang++; do
        compile "${compiler}" "${name}" "${san_flag}"
    done
done

# A clean run of the msan binary does not prove that libc++ is instrumented,
# so check that libc++.a references the MemorySanitizer runtime. grep reads all
# of its input, so that nm does not fail on a closed pipe.
msan_libcxx="${msan_libcxx_dir}/lib/libc++.a"
echo "=== Checking that ${msan_libcxx} is instrumented ==="
if ! nm --undefined-only "${msan_libcxx}" | grep -c '__msan_' >/dev/null; then
    echo "ERROR: ${msan_libcxx} has no references to the MemorySanitizer runtime" >&2
    exit 1
fi

# Only clang implements MemorySanitizer.
compile clang++ msan "${sanitize[msan]}"

echo "=== All binaries compiled ==="

ls -la "${dst_dir}"
