# The Linux toolchain: gcc / clang / binutils rebuilt to target the pinned
# custom glibc, shared by the CI environment (ci-env.nix) and the dev shell
# (devshell.nix). The counterpart to darwin.nix.
#
# Linux only — the pinned glibc snapshot does not build on darwin, so callers
# must not evaluate this on macOS.
{
  pkgs,
  customGlibc,
}:
let
  inherit (import ./packages.nix { inherit pkgs; })
    gccPackage
    gccVersion
    llvmPackages
    llvmVersion
    mkGcov
    mkVersionedToolLinks
    ;

  # binutils wrapped to emit binaries that reference the custom glibc
  # (dynamic linker path, library search path, RPATH).
  customBinutils = pkgs.wrapBintoolsWith {
    bintools = pkgs.binutils-unwrapped;
    libc = customGlibc;
  };

  # Rebuild gcc (specifically libstdc++ / libgcc_s) against the custom
  # glibc. The override swaps gcc.cc's bootstrap stdenv for one that uses
  # the existing gcc binary but links against the custom glibc, so the
  # resulting compiler ships runtime libraries that only reference symbols
  # available in that glibc.
  # The patch backports UBSan's __ubsan_default_suppressions() hook from
  # https://github.com/llvm/llvm-project/commit/aec3ce0ac5bd.
  # GCC 17 has it, so drop the patch when we update to GCC 17.
  customGccCc =
    (gccPackage.cc.override {
      stdenv = pkgs.stdenvAdapters.overrideCC pkgs.stdenv (
        pkgs.wrapCCWith {
          cc = gccPackage.cc;
          libc = customGlibc;
          bintools = customBinutils;
        }
      );
    }).overrideAttrs
      (old: {
        patches = (old.patches or [ ]) ++ [ ./patches/gcc-ubsan-default-suppressions.patch ];
      });

  # cc-wrapper around the rebuilt compiler, pointing at the custom glibc
  # headers and libraries. This is what we actually expose to users.
  customGcc = pkgs.wrapCCWith {
    cc = customGccCc;
    libc = customGlibc;
    bintools = customBinutils;
  };

  # gcov matching the rebuilt gcc (linked against the custom glibc), so gcovr
  # can produce coverage reports both in CI and in the dev shell.
  customGcov = mkGcov {
    name = "custom";
    cc = customGccCc;
  };

  # stdenv built around the rebuilt gcc / custom glibc. Exported as the dev
  # shell's gcc stdenv, and used below to rebuild compiler-rt so its sanitizer
  # runtimes see the custom glibc headers.
  customStdenv = pkgs.stdenvAdapters.overrideCC pkgs.stdenv customGcc;

  # Rebuild compiler-rt against the custom glibc so the sanitizer runtimes
  # don't use glibc symbols (or sysconf constants like _SC_SIGSTKSZ) that
  # only exist in newer glibc versions. scudo is dropped because its CMake
  # includes CheckAtomic with -nostdinc++ in CMAKE_REQUIRED_FLAGS, which
  # makes std::atomic unfindable in our stdenv; we don't use scudo (only
  # asan/ubsan/tsan etc.).
  customCompilerRt =
    (llvmPackages.compiler-rt.override {
      stdenv = customStdenv;
    }).overrideAttrs
      (old: {
        postPatch = (old.postPatch or "") + ''
          substituteInPlace lib/CMakeLists.txt \
            --replace-quiet 'add_subdirectory(scudo/standalone)' \
                            '# scudo/standalone disabled in xrpld ci-env'
        '';
      });

  # compiler-rt is wired into a resource-root so sanitizer runtimes
  # (libclang_rt.*.a) are found at link time; this mirrors what nixpkgs does
  # internally when building llvmPackages.clang.
  clangResourceRootCommands = ''
    rsrc="$out/resource-root"
    mkdir "$rsrc"
    ln -s "${llvmPackages.clang-unwrapped.lib}/lib/clang/${toString llvmVersion}/include" "$rsrc/include"
    ln -s "${customCompilerRt.out}/lib" "$rsrc/lib"
    ln -s "${customCompilerRt.out}/share" "$rsrc/share" || true
    echo "-resource-dir=$rsrc" >> $out/nix-support/cc-cflags
    # compiler-rt ships the sanitizer/profile/xray interface headers (e.g.
    # <sanitizer/lsan_interface.h>) in its `dev` output. In a normal Nix
    # build these reach the include path because compiler-rt is propagated
    # via depsTargetTargetPropagated and stdenv's setup hooks add its
    # dev/include. The CI image runs clang outside a Nix stdenv (binaries
    # on PATH, no setup hooks), so that never happens; add the headers
    # explicitly. gcc ships its own copy, which is why this is clang-only.
    echo "-isystem ${customCompilerRt.dev}/include" >> $out/nix-support/cc-cflags
  '';

  # cc-wrapper around clang, pointing at the custom glibc headers and
  # libraries. Reuses the rebuilt gcc for libstdc++ / libgcc_s so that
  # C++ binaries produced by clang also only reference symbols available
  # in the custom glibc.
  customClang = pkgs.wrapCCWith {
    cc = llvmPackages.clang-unwrapped;
    libc = customGlibc;
    bintools = customBinutils;
    gccForLibs = customGccCc;
    extraPackages = [ customCompilerRt ];
    extraBuildCommands = clangResourceRootCommands;
  };
  # Strip the generic cc/c++/cpp symlinks from the clang wrapper so it can
  # coexist with the gcc wrapper in buildEnv. gcc remains the default
  # compiler (cc/c++/cpp); clang is invoked explicitly as clang/clang++.
  customClangForCiEnv = pkgs.symlinkJoin {
    name = "clang-wrapper-custom-for-ci-env";
    paths = [ customClang ];
    postBuild = ''
      rm -f $out/bin/cc $out/bin/c++ $out/bin/cpp
    '';
  };

  customClangStdenv = pkgs.stdenvAdapters.overrideCC pkgs.stdenv customClang;

  gccLibDir = "${customGccCc}/lib/gcc/${pkgs.stdenv.targetPlatform.config}/${customGccCc.version}";

  libcxxMsan = import ./msan-libcxx.nix {
    inherit pkgs llvmPackages;
    clangStdenv = customClangStdenv;
  };

  # customClang with the MSan-instrumented libc++ as its C++ standard library,
  # which a MemorySanitizer build needs in place of the uninstrumented libstdc++.
  msanClang = pkgs.wrapCCWith {
    cc = llvmPackages.clang-unwrapped;
    libc = customGlibc;
    bintools = customBinutils;
    gccForLibs = customGccCc;
    libcxx = libcxxMsan;
    extraPackages = [ customCompilerRt ];
    # With a libcxx, the wrapper leaves out the library directory of the libcxx and the gcc
    # directory, which a `--target` argument needs.
    extraBuildCommands = clangResourceRootCommands + ''
      echo "-L${pkgs.lib.getLib libcxxMsan}/lib" >> "''${out}/nix-support/cc-ldflags"
      echo "-B${gccLibDir}" >> "''${out}/nix-support/cc-cflags"
      echo "-L${gccLibDir}" >> "''${out}/nix-support/cc-ldflags"
    '';
  };

  # The clang sanitizer runtimes run it to name the functions of a report.
  llvmSymbolizerLink = pkgs.linkFarm "llvm-symbolizer-link" [
    {
      name = "bin/llvm-symbolizer";
      path = "${llvmPackages.llvm}/bin/llvm-symbolizer";
    }
  ];

  # The MSan wrapper under names that do not collide with customClang. The
  # wrapper takes C or C++ from the program it was built for, not from its name.
  msanClangLinks = pkgs.linkFarm "msan-clang-links" [
    {
      name = "bin/msan-clang";
      path = "${msanClang}/bin/clang";
    }
    {
      name = "bin/msan-clang++";
      path = "${msanClang}/bin/clang++";
    }
  ];
in
{
  # For an environment that only puts binaries on PATH.
  toolchain = [
    customGcc
    customGcov
    customClangForCiEnv
    customBinutils
    (mkVersionedToolLinks {
      name = "gcc";
      package = customGcc;
      version = gccVersion;
      tools = [
        "gcc"
        "g++"
        "cpp"
      ];
    })
    (mkVersionedToolLinks {
      name = "clang";
      package = customClang;
      version = llvmVersion;
      tools = [
        "clang"
        "clang++"
      ];
    })
    msanClangLinks
    llvmSymbolizerLink
  ];

  clang = customClang;
  gccStdenv = customStdenv;
  clangStdenv = customClangStdenv;
  gcov = customGcov;

  # For the clang-msan dev shell.
  inherit msanClangLinks;
}
