#!/bin/bash
# Check the MemorySanitizer-instrumented libc++ during the Docker image build.
#
# 1. <prefix> has the libc++ headers and the static libc++.a.
# 2. libc++.a is instrumented: it references the MSan runtime.
# 3. libc++.a carries libc++abi, which static linking needs.
# 4. libc++ is of the LLVM release of clang++.
# 5. clang++ builds <source> with MSan against <prefix>, linking libc++
#    statically as xrpld does, and the binary runs clean.
#
# Steps 1-3 need no compiler, and they run first.

set -eo pipefail

prefix="${1:?usage: $0 <prefix> <source> <work_dir>}"
source="${2:?usage: $0 <prefix> <source> <work_dir>}"
work_dir="${3:?usage: $0 <prefix> <source> <work_dir>}"

# Layout of a libc++ install prefix.
headers_dir="${prefix}/include/c++/v1"
archive="${prefix}/lib/libc++.a"
# The libc++ header that defines _LIBCPP_VERSION, which spells LLVM release
# X.Y.Z as X * 10000 + Y * 100 + Z (230100 for 23.1.0).
version_header="${headers_dir}/__config"
# Every MSan-instrumented object calls into the runtime through these.
msan_symbol_prefix="__msan_"
# Defined by libc++abi. Present in libc++.a only when libc++abi is merged in.
cxxabi_symbol="__cxa_throw"
# Passed to <source> as MSAN_LIBCXX_PASS_MARKER. It prints it on success.
pass_marker="MSan libc++ check passed"

function fail() {
    echo "ERROR: $*" >&2
    exit 1
}

echo "=== Checking the MSan libc++ at ${prefix} ==="

[ -d "${headers_dir}" ] || fail "no libc++ headers at ${headers_dir}"
[ -f "${archive}" ] || fail "no static libc++ at ${archive}"

# Read the symbol tables into variables first: `nm | grep -q` would fail
# under pipefail when grep exits at the first match and nm gets SIGPIPE.
undefined_symbols="$(nm --undefined-only "${archive}" 2>/dev/null)" ||
    fail "cannot read the symbols of ${archive}"
defined_symbols="$(nm --defined-only "${archive}" 2>/dev/null)" ||
    fail "cannot read the symbols of ${archive}"

grep -q "${msan_symbol_prefix}" <<<"${undefined_symbols}" ||
    fail "${archive} is not instrumented: it has no ${msan_symbol_prefix}* references"
grep -qE "[[:space:]]T[[:space:]]${cxxabi_symbol}\$" <<<"${defined_symbols}" ||
    fail "${archive} does not define ${cxxabi_symbol}: libc++abi is not merged in"

echo "OK: headers present, ${archive} instrumented and carries libc++abi"

clang_version="$(clang++ -dumpversion)" ||
    fail "cannot read the version of clang++"
IFS=. read -r major minor patch <<<"${clang_version}"
expected_version=$((major * 10000 + minor * 100 + patch))
libcxx_version="$(sed -nE 's/^#[[:space:]]*define[[:space:]]+_LIBCPP_VERSION[[:space:]]+([0-9]+)$/\1/p' "${version_header}")"
[ "${libcxx_version}" = "${expected_version}" ] ||
    fail "libc++ ${libcxx_version:-(unknown)} is not of clang++ ${clang_version} (${expected_version})"

echo "OK: libc++ ${libcxx_version} matches clang++ ${clang_version}"

mkdir -p "${work_dir}"
binary="${work_dir}/$(basename "${source}" .cpp)"

# The flags SANITIZERS=memory builds use with MSAN_LIBCXX_DIR. -nostdinc++
# also makes the Nix clang wrapper drop its libstdc++ include paths.
compile_cmd=(
    clang++ -std=c++23 -O1 -g
    -fno-omit-frame-pointer
    -fsanitize=memory -fsanitize-memory-track-origins=2
    -stdlib=libc++ -nostdinc++ -isystem "${headers_dir}"
    -L"${prefix}/lib" -static-libstdc++
    -pthread
    -DMSAN_LIBCXX_PASS_MARKER="\"${pass_marker}\""
    "${source}" -o "${binary}"
)
echo "=== Compiling ${source} ==="
echo "Compile cmd: ${compile_cmd[*]}"
"${compile_cmd[@]}"

echo "=== Running ${binary} ==="
set +e
output="$("${binary}" 2>&1)"
rc=$?
set -e
echo "${output}"

[ "${rc}" -eq 0 ] || fail "expected exit code 0 from ${binary}, got ${rc}"
grep -qF "${pass_marker}" <<<"${output}" ||
    fail "expected '${pass_marker}' from ${binary}"

echo "OK: '${pass_marker}' detected"
