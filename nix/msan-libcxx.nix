# libc++ and libc++abi instrumented with MemorySanitizer, as the flake package
# `msan-libcxx`. SANITIZERS=memory builds link it instead of the uninstrumented
# libstdc++: MSan reports a read of memory that uninstrumented code wrote, so
# the C++ library must be instrumented too. Not part of the CI environment:
# nix/docker/Dockerfile builds it as a package of its own and adds it to the
# image in separate layers.
#
# Built from the nixpkgs libc++ of the same llvmPackages as clang, so the LLVM
# release matches, and with the custom-glibc clang, so it needs only the custom
# glibc and links the same MSan runtime. nixpkgs already merges libc++abi into
# libc++.a, which static linking needs.
#
# Linux only, like linux.nix: flake.nix asks for it on Linux only.
{
  pkgs,
  customGlibc,
  ...
}:
let
  inherit (import ./packages.nix { inherit pkgs; }) llvmPackages;
  linux = import ./linux.nix { inherit pkgs customGlibc; };

  # The LLVM_USE_SANITIZER mode: MemorySanitizer that also records where each
  # uninitialized value came from, as the SANITIZERS=memory builds do
  # (-fsanitize-memory-track-origins).
  sanitizer = "MemoryWithOrigins";
in
(llvmPackages.libcxx.override {
  stdenv = linux.clangStdenv;
}).overrideAttrs
  (old: {
    pname = "libcxx-msan";
    # One prefix with both include/c++/v1 and lib/, the layout MSAN_LIBCXX_DIR
    # names.
    outputs = [ "out" ];
    cmakeFlags = old.cmakeFlags ++ [
      (pkgs.lib.cmakeFeature "LLVM_USE_SANITIZER" sanitizer)
    ];
    # _FORTIFY_SOURCE turns calls such as memcpy and mbsrtowcs into glibc's
    # __*_chk variants. MSan does not intercept those, so the memory they write
    # would read as uninitialized. Disabling fortify also disables fortify3.
    hardeningDisable = (old.hardeningDisable or [ ]) ++ [ "fortify" ];
  })
