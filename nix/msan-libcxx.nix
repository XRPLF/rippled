# libc++ and libc++abi instrumented with MemorySanitizer. The msan-clang
# wrapper of linux.nix uses it as its C++ standard library.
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
    cmakeFlags = old.cmakeFlags ++ [
      (pkgs.lib.cmakeFeature "LLVM_USE_SANITIZER" "MemoryWithOrigins")
    ];
    # _FORTIFY_SOURCE turns calls such as memcpy and mbsrtowcs into glibc's
    # __*_chk variants. MSan does not intercept those, so the memory they write
    # would read as uninitialized. Disabling fortify also disables fortify3.
    hardeningDisable = (old.hardeningDisable or [ ]) ++ [ "fortify" ];
    # An uninstrumented libc++ also builds and links, so only this check finds it.
    # The bintools setup hook of the stdenv exports NM. grep reads all of its
    # input, so that nm does not fail on a closed pipe.
    doInstallCheck = true;
    installCheckPhase = ''
      runHook preInstallCheck
      archive="''${out}/lib/libc++.a"
      if ! "''${NM}" --undefined-only "''${archive}" | grep -c '__msan_' >/dev/null; then
        echo "ERROR: ''${archive} has no references to the MemorySanitizer runtime" >&2
        exit 1
      fi
      runHook postInstallCheck
    '';
  })
