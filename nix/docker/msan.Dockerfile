# The MSan variant of a nix CI image: BASE_IMAGE, a plain nix-<distro> image,
# plus the MemorySanitizer-instrumented libc++ of the `msan-libcxx` flake
# package. Build it from the commit BASE_IMAGE was built from, so libc++ and the
# image's clang come from the same nix files. See nix/docker/README.md.
ARG BASE_IMAGE

FROM ${BASE_IMAGE} AS base

# Nix builder
FROM nixos/nix:latest AS builder

RUN mkdir -p ~/.config/nix && \
    echo "experimental-features = nix-command flakes" >> ~/.config/nix/nix.conf

COPY flake.nix flake.lock rust-toolchain.toml /tmp/build/
COPY nix/ /tmp/build/nix/
WORKDIR /tmp/build

RUN nix \
    --option filter-syscalls false \
    build .#msan-libcxx

# Copy the store paths of the libc++ closure that BASE_IMAGE lacks. Its glibc
# and gcc libraries are already there, as the same store paths.
RUN --mount=type=bind,from=base,source=/nix/store,target=/tmp/base-store <<EOF
set -eu
mkdir /tmp/msan-libcxx-closure
closure="$(nix-store -qR result/)"
for path in ${closure}; do
    in_base="/tmp/base-store/${path#/nix/store/}"
    if [ ! -e "${in_base}" ] && [ ! -L "${in_base}" ]; then
        cp -R "${path}" /tmp/msan-libcxx-closure/
    fi
done
readlink -f result > /tmp/msan-libcxx-path
EOF

# Final image
FROM base AS final

SHELL ["/bin/bash", "-e", "-o", "pipefail", "-c"]

COPY --from=builder /tmp/msan-libcxx-closure /nix/store
COPY --from=builder /tmp/msan-libcxx-path /tmp/msan-libcxx-path

# Install prefix of the instrumented libc++, with include/c++/v1 and lib/.
# SANITIZERS=memory builds read it to replace the uninstrumented libstdc++.
ENV MSAN_LIBCXX_DIR="/nix/msan-libcxx"

RUN ln -s "$(cat /tmp/msan-libcxx-path)" "${MSAN_LIBCXX_DIR}" && \
    rm /tmp/msan-libcxx-path

# Sanity-check that the libc++ is complete, instrumented and of clang's LLVM
# release, and that clang++ builds and runs a MemorySanitizer binary against it.
COPY nix/docker/test_files/msan/ /tmp/test_files/msan/
RUN /tmp/test_files/msan/check-msan-libcxx.sh "${MSAN_LIBCXX_DIR}" /tmp/test_files/msan/msan-libcxx.cpp /tmp/msan-libcxx-bin
