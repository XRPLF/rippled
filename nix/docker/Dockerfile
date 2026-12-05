ARG BASE_IMAGE=nixos/nix:latest

# Nix builder
FROM nixos/nix:latest AS builder-source

RUN mkdir -p ~/.config/nix && \
    echo "experimental-features = nix-command flakes" >> ~/.config/nix/nix.conf

# Copy our source and setup our working dir.
COPY nix/ci-env.nix /tmp/build/nix/ci-env.nix
COPY nix/linux.nix /tmp/build/nix/linux.nix
COPY nix/msan-libcxx.nix /tmp/build/nix/msan-libcxx.nix
COPY nix/packages.nix /tmp/build/nix/packages.nix
COPY nix/rust-nightly.sh /tmp/build/nix/rust-nightly.sh
COPY nix/rust.nix /tmp/build/nix/rust.nix
COPY nix/utils.nix /tmp/build/nix/utils.nix
COPY flake.nix /tmp/build/
COPY flake.lock /tmp/build/
COPY rust-toolchain.toml /tmp/build/
WORKDIR /tmp/build

FROM builder-source AS builder

# Build our Nix CI environment (all build tools in a single store path)
RUN nix \
    --option filter-syscalls false \
    build

# Copy the Nix store closure into a directory. The Nix store closure is the
# entire set of Nix store values that we need for our build.
RUN mkdir /tmp/nix-store-closure && \
    cp -R $(nix-store -qR result/) /tmp/nix-store-closure

# Build the MemorySanitizer-instrumented libc++. It is a package, a closure and
# a pair of image layers of its own, so that it can move to a separate stage or
# image without a change to the CI environment.
RUN nix \
    --option filter-syscalls false \
    build .#msan-libcxx --out-link result-msan-libcxx

# Copy the store paths of the libc++ closure that the CI environment lacks, and
# make a link to the install prefix of the libc++.
RUN <<EOF
set -eu
mkdir -p /tmp/msan-libcxx/store /tmp/msan-libcxx/link
nix-store -qR result/ | sort >/tmp/ci-env-paths
nix-store -qR result-msan-libcxx/ | sort >/tmp/msan-libcxx-paths
for path in $(comm -13 /tmp/ci-env-paths /tmp/msan-libcxx-paths); do
    cp -R "${path}" /tmp/msan-libcxx/store/
done
ln -s "$(readlink -f result-msan-libcxx)" /tmp/msan-libcxx/link/msan-libcxx
EOF

# Final image
FROM ${BASE_IMAGE} AS final

ARG BASE_IMAGE

# bash is not located at /bin/bash in nixos/nix, so we need to create a symlink to it.
RUN if echo "${BASE_IMAGE}" | grep -qiE 'nixos'; then \
        ln -s /root/.nix-profile/bin/bash /bin/bash; \
    fi

# Use Bash as the default shell for RUN commands, using the options
# `set -o errexit -o pipefail`, and as the entrypoint.
SHELL ["/bin/bash", "-e", "-o", "pipefail", "-c"]
ENTRYPOINT ["/bin/bash"]

# Copy /nix/store and the env symlink tree
COPY --from=builder /tmp/nix-store-closure /nix/store
COPY --from=builder /tmp/build/result /nix/ci-env

ENV PATH="/nix/ci-env/bin:${PATH}"

# Copy the MemorySanitizer-instrumented libc++ and the link to its install
# prefix, which has include/c++/v1 and lib/. A SANITIZERS=memory build reads
# MSAN_LIBCXX_DIR to replace the uninstrumented libstdc++.
COPY --from=builder /tmp/msan-libcxx/store /nix/store
COPY --from=builder /tmp/msan-libcxx/link /nix
ENV MSAN_LIBCXX_DIR="/nix/msan-libcxx"

# Point HTTPS clients (git, curl, conan, ...) at the CA bundle shipped in the
# Nix CI environment, so TLS verification works without ca-certificates being
# installed in the system. Nix's Python certifi (used by Conan) reads only
# NIX_SSL_CERT_FILE, falling back to its own copy otherwise.
ENV SSL_CERT_FILE="/nix/ci-env/etc/ssl/certs/ca-bundle.crt"
ENV GIT_SSL_CAINFO="/nix/ci-env/etc/ssl/certs/ca-bundle.crt"
ENV NIX_SSL_CERT_FILE="/nix/ci-env/etc/ssl/certs/ca-bundle.crt"

# Externally-built dynamically-linked ELF binaries hard-code the loader path
# (e.g. /lib64/ld-linux-x86-64.so.2) in their PT_INTERP header. Install it
# from the Nix store when the base image doesn't already provide one.
COPY bin/nix/default-loader-path.sh /usr/local/bin/default-loader-path.sh

RUN <<EOF
target="$(/usr/local/bin/default-loader-path.sh)"

if [ ! -e "${target}" ]; then
    # Use the loader from the same glibc that gcc links libc against, so
    # ld-linux and libc/libpthread share GLIBC_PRIVATE symbols at runtime.
    src="$(dirname "$(gcc -print-file-name=libc.so.6)")/$(basename "${target}")"
    [ -e "${src}" ] || { echo "ld-linux not found at ${src}" >&2; exit 1; }
    mkdir -p "$(dirname "${target}")"
    cp "${src}" "${target}"
fi
EOF

COPY bin/check-tools.sh /tmp/check-tools.sh
RUN /tmp/check-tools.sh

# Sanity-check that the g++/clang++ are able to build binaries, including sanitizer-instrumented ones.
COPY nix/docker/test_files/cpp/ /tmp/test_files/cpp/
RUN /tmp/test_files/cpp/compile-sources.sh /tmp/test_files/cpp/sources /tmp/cpp-bins

# Sanity-check that the libc++ is complete, instrumented and of clang's LLVM
# release, and that clang++ builds and runs a MemorySanitizer binary against it.
COPY nix/docker/test_files/msan/ /tmp/test_files/msan/
RUN /tmp/test_files/msan/check-msan-libcxx.sh "${MSAN_LIBCXX_DIR}" /tmp/test_files/msan/msan-libcxx.cpp /tmp/msan-bins

# Sanity-check that rustc is able to build binaries, including ones that rely on
# the runtime overflow check.
COPY nix/docker/test_files/rust/ /tmp/test_files/rust/
RUN /tmp/test_files/rust/compile-sources.sh /tmp/test_files/rust/sources /tmp/rust-bins

# Tester: start from a clean BASE_IMAGE, install sanitizer runtime libraries,
# and run the compiled test binaries to verify they execute correctly.
FROM ${BASE_IMAGE} AS tester

ARG BASE_IMAGE

# bash is not located at /bin/bash in nixos/nix, so we need to create a symlink to it.
RUN if echo "${BASE_IMAGE}" | grep -qiE 'nixos'; then \
        ln -s /root/.nix-profile/bin/bash /bin/bash; \
    fi

SHELL ["/bin/bash", "-e", "-o", "pipefail", "-c"]

# Sanity-check that the built binaries run correctly in the vanilla base image, with the necessary sanitizer runtime libraries installed.
COPY bin/install/sanitizer-libs.sh /tmp/install-sanitizer-libs.sh
COPY nix/docker/test_files/cpp/run-binaries.sh /tmp/test_files/cpp/run-binaries.sh
COPY nix/docker/test_files/rust/run-binaries.sh /tmp/test_files/rust/run-binaries.sh
COPY --from=final /tmp/cpp-bins /tmp/cpp-bins
COPY --from=final /tmp/rust-bins /tmp/rust-bins

# Sanity-check that the CA bundle shipped in the Nix CI environment distrusts
# the compromised eMudhra roots.
COPY bin/check-distrusted-roots.sh /tmp/check-distrusted-roots.sh
COPY --from=final /nix/ci-env/etc/ssl/certs/ca-bundle.crt /tmp/ca-bundle.crt

RUN <<EOF
/tmp/check-distrusted-roots.sh /tmp/ca-bundle.crt
if echo "${BASE_IMAGE}" | grep -qiE 'nixos'; then
    echo "Skipping running binaries on NixOS."
else
    /tmp/install-sanitizer-libs.sh
    /tmp/test_files/cpp/run-binaries.sh /tmp/cpp-bins
    /tmp/test_files/rust/run-binaries.sh /tmp/rust-bins
fi
touch /tmp/tests-passed
EOF

# Output: the final image, gated on a successful test run in the tester stage.
# Copying the sentinel from tester creates a hard build dependency: if the test
# run above failed, this stage — and the overall build — fails too.
FROM final
COPY --from=tester /tmp/tests-passed /tmp/tests-passed
