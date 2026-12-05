# libc++ and libc++abi instrumented with MemorySanitizer, which SANITIZERS=memory
# builds link instead of the uninstrumented libstdc++.
{
  pkgs,
  llvmPackages,
  clangStdenv,
}:
(llvmPackages.libcxx.override {
  stdenv = clangStdenv;
}).overrideAttrs
  (old: {
    pname = "libcxx-msan";
    # One prefix with both include/c++/v1 and lib/, the layout MSAN_LIBCXX_DIR
    # names.
    outputs = [ "out" ];
    cmakeFlags = old.cmakeFlags ++ [
      (pkgs.lib.cmakeFeature "LLVM_USE_SANITIZER" "MemoryWithOrigins")
    ];
    # _FORTIFY_SOURCE turns calls such as memcpy and mbsrtowcs into glibc's
    # __*_chk variants. MSan does not intercept those, so the memory they write
    # would read as uninitialized. Disabling fortify also disables fortify3.
    hardeningDisable = (old.hardeningDisable or [ ]) ++ [ "fortify" ];
  })
