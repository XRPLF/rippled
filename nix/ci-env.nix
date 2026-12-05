# The environment CI builds in: every tool on PATH, no Nix stdenv setup hooks.
# Baked into the `nix-*` Docker images on Linux (see nix/docker), built on the
# runner on macOS (see .github/actions/setup-nix-env).
{
  pkgs,
  customGlibc,
  ...
}:
let
  inherit (import ./packages.nix { inherit pkgs customGlibc; })
    cacert
    commonPackages
    llvmPackages
    ;

  # Each forces something absent on the other platform, so both stay lazy.
  linux = import ./linux.nix { inherit pkgs customGlibc; };
  darwin = import ./darwin.nix { inherit pkgs; };

  # Nix-built tools (git, curl, Conan's certifi) read NIX_SSL_CERT_FILE, which
  # the macOS runners point at their Nix profile's bundle, frozen at install
  # time. The Linux images set it in nix/docker/Dockerfile.
  caEnv = {
    NIX_SSL_CERT_FILE = "${cacert}/etc/ssl/certs/ca-bundle.crt";
  };

  # What a buildEnv cannot express: environment variables. $GITHUB_ENV format;
  # `set -a; . env; set +a` loads it in a shell.
  darwinEnv = pkgs.writeTextDir "share/xrpld-ci-env/env" (
    pkgs.lib.concatStrings (
      pkgs.lib.mapAttrsToList (name: value: "${name}=${value}\n") (
        darwin.sdkEnv // darwin.libresolvEnv // caEnv
      )
    )
  );

  toolchain =
    if pkgs.stdenv.hostPlatform.isLinux then linux.toolchain else (darwin.toolchain ++ [ darwinEnv ]);
in
{
  default = pkgs.buildEnv {
    name = "xrpld-ci-env";
    paths =
      commonPackages
      ++ toolchain
      ++ [
        # CA certificate bundle so HTTPS clients (git, curl, conan) can verify
        # TLS connections without ca-certificates being installed in the system.
        cacert
      ];
    pathsToLink = [
      "/bin"
      "/etc/ssl/certs"
      "/lib"
      "/include"
      "/share"
    ];
  };
}
# A package of its own, so that the default package does not depend on it.
// pkgs.lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
  msan-libcxx = import ./msan-libcxx.nix {
    inherit pkgs llvmPackages;
    inherit (linux) clangStdenv;
  };
}
