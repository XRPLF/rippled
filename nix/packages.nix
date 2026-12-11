# cspell:words boostorg clangbuildanalyzer gnumake nettools truststore
{
  pkgs,
  # With the custom glibc, the clang tools (clang-tidy, ...) parse code with the
  # Linux custom toolchain's headers, i.e. the same glibc and libstdc++ as the
  # build. Without it, they use the nixpkgs default compiler's.
  customGlibc ? null,
}:
let
  # Compiler versions used across the dev shell and the CI environment.
  # Docs link here and scripts read the version off the tools;
  # only the clang-format rev in .pre-commit-config.yaml
  # has to be bumped alongside llvmVersion.
  gccVersion = 15;
  llvmVersion = 23;

  gccPackage = pkgs."gcc${toString gccVersion}";
  llvmPackages =
    let
      stock = pkgs."llvmPackages_${toString llvmVersion}";
      # libc++ 22 (macOS 27 SDK) breaks Boost.ICL < 1.92 (boostorg/icl#51); keep the 26 SDK's.
      # TODO: drop once Boost >= 1.92.0.
      libcxx = pkgs.darwin.libcxx.overrideAttrs {
        version = "21.1.6+apple-sdk-${pkgs.apple-sdk_26.version}";
        inherit (pkgs.apple-sdk_26) src;
      };
      clang = stock.clang.override { inherit libcxx; };
    in
    if pkgs.stdenv.hostPlatform.isDarwin then
      stock
      // {
        inherit clang;
        stdenv = pkgs.overrideCC stock.stdenv clang;
        clang-tools = stock.clang-tools.override { inherit clang; };
      }
    else
      stock;

  # Bound explicitly so it tracks llvmPackages above, not the `with pkgs` default.
  # isLinux first: darwin must not evaluate the custom glibc.
  clangTools = llvmPackages.clang-tools.override (
    pkgs.lib.optionalAttrs (pkgs.stdenv.hostPlatform.isLinux && customGlibc != null) {
      inherit (import ./linux.nix { inherit pkgs customGlibc; }) clang;
    }
  );

  # Conan 2.33 is the first release whose settings.yml accepts clang 23.
  # TODO: drop once nixpkgs ships it.
  conan = pkgs.conan.overridePythonAttrs (old: {
    version = "2.33.0";
    src = pkgs.fetchFromGitHub {
      owner = "conan-io";
      repo = "conan";
      tag = "2.33.0";
      hash = "sha256-FDJjesqvPiAUAEjeqQt088Vnet/KXHbUyEPytP9MyG4=";
    };
    dependencies = old.dependencies ++ [ pkgs.python3Packages.truststore ];
    # The upstream test suite takes long and needs network access.
    doCheck = false;
  });

  rust = import ./rust.nix { inherit pkgs; };

  # Nix wraps its toolchain so that binaries are exposed only under unsuffixed
  # names (gcc, g++, clang-tidy, ...). Several tools probe for a
  # version-suffixed name first and fall back to a system binary on the PATH
  # when Nix doesn't provide it:
  #   - Conan's Boost recipe looks up `g++-<major>` before plain `g++`.
  #   - bin/pre-commit/clang_tidy_check.py looks up `run-clang-tidy-<v>`
  #     before the unsuffixed name.
  # On a host that also has the matching system binary
  # (e.g. Ubuntu's `/usr/bin/g++-<v>` or `clang-tidy-<v>`),
  # the probe escapes Nix and mixes a system tool into the Nix environment.
  # Generate version-suffixed symlinks next to a package's tools
  # so those probes resolve to the Nix ones.
  #
  # Compiler links must point at whichever compiler is active in a given
  # environment (the plain stdenv compiler in the dev shell, the custom-glibc
  # wrappers in ci-env.nix), so those callers pass their own `package`; the
  # clang tooling is environment-independent and is linked in commonPackages.
  #
  # Exec wrappers, not symlinks: the nixpkgs clang-tools wrapper dispatches on
  # `$(basename $0)-unwrapped`, which a suffixed symlink turns into a dead path.
  mkVersionedToolLinks =
    {
      name,
      package,
      version,
      tools,
    }:
    pkgs.symlinkJoin {
      name = "${name}-${toString version}-versioned-links";
      paths = map (
        tool:
        pkgs.writeShellScriptBin "${tool}-${toString version}" ''
          exec "${package}/bin/${tool}" "$@"
        ''
      ) tools;
    };

  # The cc-wrapper doesn't re-export gcov, but coverage tooling (gcovr) needs a
  # gcov that exactly matches the compiler. Surface it from a gcc `cc` output.
  mkGcov =
    { name, cc }:
    pkgs.linkFarm "gcov-${name}" [
      {
        name = "bin/gcov";
        path = "${cc}/bin/gcov";
      }
    ];

  # Analyses jemalloc heap profiles. Only the script is surfaced: the package
  # also holds the library and headers, which the build must take from Conan.
  jeprof = pkgs.linkFarm "jeprof" [
    {
      name = "bin/jeprof";
      path = "${pkgs.jemalloc}/bin/jeprof";
    }
  ];

  clangToolLinks = mkVersionedToolLinks {
    name = "clang-tools";
    package = clangTools;
    version = llvmVersion;
    tools = [
      "clang-tidy"
      "clang-apply-replacements"
      "clang-format"
      "run-clang-tidy"
    ];
  };
in
{
  inherit (pkgs) cacert;
  inherit
    gccVersion
    llvmVersion
    gccPackage
    llvmPackages
    mkVersionedToolLinks
    mkGcov
    ;

  commonPackages =
    (with pkgs; [
      clangToolLinks
      ccache
      clangbuildanalyzer
      clangTools
      cmake
      conan
      curlMinimal # needed for codecov/codecov-action
      doxygen
      file # needed for cpack in Clio
      gcovr
      gh
      git
      git-cliff
      git-lfs
      gnumake
      gnupg # needed for signing commits & codecov/codecov-action
      graphviz
      jeprof
      jq
      less # needed for git diff
      mold
      nettools # provides netstat, used to debug failures in CI
      ninja
      patchelf
      perl # needed for openssl
      pkg-config
      pre-commit
      python3
      vim
      zip
    ])
    ++ rust.packages;
}
