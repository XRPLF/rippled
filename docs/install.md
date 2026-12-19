# Installing xrpld

> [!NOTE]
> These instructions apply to packages published from 2026-08-19 onwards.

`xrpld` is published as DEB and RPM packages for 64-bit x86 Linux.
Use APT on Debian-based distributions such as Debian and Ubuntu,
and DNF on Red Hat-based distributions such as RHEL, AlmaLinux, and Rocky Linux,
where `yum` is a symlink to `dnf`.
To build from source instead, see [BUILD.md](../BUILD.md).

## Requirements

Linux is the only operating system officially supported for running `xrpld`;
macOS and Windows builds are for development only.

Any x86-64 Linux distribution with APT or DNF and glibc 2.31 or newer should work
(see [How libc is handled](../nix/docker/README.md#how-libc-is-handled)).
CI tests the packages on Debian 11–13, Ubuntu 20.04–26.04,
RHEL (UBI) 9–10, AlmaLinux 9–10, and Rocky Linux 9–10.

For the hardware needed to run a node,
see [System Requirements](https://xrpl.org/system-requirements.html).

## Release channels

Packages are published to four channels:

- `stable` - production releases
- `rc` - release candidates
- `beta` - beta builds
- `develop` - every push to the [`develop` branch](https://github.com/XRPLF/xrpld/tree/develop)

See [Publishing packages](../package/README.md#publishing-packages) for how channels are produced.

The instructions below use `stable`.
To follow another channel, replace `stable` with its name
wherever it appears in the repository configuration.

> [!WARNING]
> Channels other than `stable` may be broken at any time.
> Do not use them for production servers.

## Install the xrpld package

### With the APT package manager

1.  Install utilities:

    ```bash
    sudo apt update -y
    sudo apt install -y apt-transport-https ca-certificates curl gnupg
    ```

2.  Add the XRPL Foundation package-signing key to your list of trusted keys:

    ```bash
    sudo install -d -m 0755 /etc/apt/keyrings
    sudo curl -fsS https://packages.xrplf.org/xrplf.asc -o /etc/apt/keyrings/xrplf.asc
    ```

3.  Check the fingerprint of the newly-added key:

    ```bash
    gpg --show-keys /etc/apt/keyrings/xrplf.asc
    ```

    The output should be:

    ```text
    pub   rsa4096 2026-08-18 [SC]
          B655416741221F780FBCFBC9AA84D41A11D29FA9
    uid                      XRPLF Packages <distribution@xrplf.org>
    ```

    In particular, make sure that the fingerprint matches.

4.  Add the repository, using the channel you picked in [Release channels](#release-channels):

    ```bash
    echo "deb [signed-by=/etc/apt/keyrings/xrplf.asc] https://packages.xrplf.org/repository/deb-stable any main" | \
        sudo tee /etc/apt/sources.list.d/xrplf.list
    ```

5.  Fetch the repository:

    ```bash
    sudo apt -y update
    ```

6.  Install the `xrpld` software package:

    ```bash
    sudo apt -y install xrpld
    ```

### With the DNF package manager

1.  Add the XRPL Foundation package-signing key:

    ```bash
    sudo rpm --import https://packages.xrplf.org/xrplf.asc
    ```

2.  Add the repository, using the channel you picked in [Release channels](#release-channels):

    ```bash
    cat << 'REPOFILE' | sudo tee /etc/yum.repos.d/xrplf.repo
    [xrplf-stable]
    name=XRP Ledger Packages
    enabled=1
    baseurl=https://packages.xrplf.org/repository/rpm-stable/$basearch/
    gpgcheck=1
    repo_gpgcheck=1
    gpgkey=https://packages.xrplf.org/xrplf.asc
    REPOFILE
    ```

    `gpgcheck=1` verifies each package against the key above.
    `repo_gpgcheck=1` verifies the repository metadata, which the server signs with the same key.

3.  Install the `xrpld` package:

    ```bash
    sudo dnf install -y xrpld
    ```

### Optional: the assert-enabled build

Every channel also carries `xrpld-assert` as a DEB, the same build with assertions
enabled, for diagnosing a problem on a non-production server.
It installs the same files as `xrpld` and replaces it, so install one or the other:

```bash
sudo apt -y install xrpld-assert # APT removes xrpld itself
```

Switching stops the service, since it is a removal and an installation rather than an upgrade,
and APT starts it again.
Install `xrpld` the same way to switch back.

### Optional: the sanitizer builds

For diagnosing a problem on a non-production server, there are also DEB packages
built in Release mode, with assertions enabled and one sanitizer each.
The name of a package starts with `xrpld-gcc-release` or `xrpld-clang-release`, for its compiler:

| Suffix   | Compiler   | Sanitizer                  | Reports                           |
| -------- | ---------- | -------------------------- | --------------------------------- |
| `-asan`  | gcc, clang | AddressSanitizer           | memory errors and leaks           |
| `-ubsan` | gcc, clang | UndefinedBehaviorSanitizer | undefined behavior                |
| `-msan`  | clang      | MemorySanitizer            | reads of uninitialized memory     |
| `-tsan`  | clang      | ThreadSanitizer            | data races, lock order inversions |

Each installs the same files as `xrpld` and replaces it, in the same way as `xrpld-assert`:

```bash
sudo apt -y install xrpld-clang-release-asan # APT removes xrpld itself
```

A release publishes these packages after `xrpld`, so a new version of them appears later, and a
failed sanitizer build can leave a version without them.

A sanitizer build runs slower than `xrpld` and uses more memory.

The binary of a sanitizer package keeps its debug symbols, and the package also installs the
`llvm` package.
The sanitizer needs the symbols to name the functions and the source files in a report.
A Clang build also needs the `llvm-symbolizer` tool of the `llvm` package.
A GCC build does not use that tool.
To save disk space, install `llvm` first without the packages that it recommends:

```bash
sudo apt -y install --no-install-recommends llvm
sudo apt -y install xrpld-clang-release-asan
```

The binary of a sanitizer package has its options and suppressions built in, so the service and a
command from a shell both use them.
With them, each build stops at the first finding that is not suppressed.
A memory leak is the exception: the AddressSanitizer build reports it when the process exits, and
the exit status is then 1.

The sanitizer writes its reports to the standard error of the process.
For the service, that is the journal:

```bash
journalctl -u xrpld.service
```

See [Sanitizer Configuration for Xrpld](./build/sanitizers.md) for how to read a report.
To see a report of the installed build, run `xrpld --sanitizer`, which causes one finding on purpose
and then exits.

To change an option, set the environment variable of the sanitizer:
`ASAN_OPTIONS`, `LSAN_OPTIONS`, `MSAN_OPTIONS`, `UBSAN_OPTIONS` or `TSAN_OPTIONS`.
An option in the variable replaces the one that is built in, and the other options stay.
A `suppressions=<file>` option adds suppressions. A built-in suppression cannot be removed.
MemorySanitizer has no suppressions.
This example lets the service of the UndefinedBehaviorSanitizer build continue after a finding.
For the AddressSanitizer, MemorySanitizer or ThreadSanitizer build, set the same option in
`ASAN_OPTIONS`, `MSAN_OPTIONS` or `TSAN_OPTIONS`:

```bash
sudo install -d -m 0755 /etc/systemd/system/xrpld.service.d
sudo tee /etc/systemd/system/xrpld.service.d/sanitizer.conf >/dev/null <<'EOF'
[Service]
Environment=UBSAN_OPTIONS=halt_on_error=false
EOF
sudo systemctl daemon-reload
sudo systemctl restart xrpld.service
```

> [!NOTE]
> The ThreadSanitizer and MemorySanitizer builds start themselves again with address space layout
> randomization disabled when the kernel's address layout does not suit them.
> A sandbox that blocks the `personality()` system call, such as Docker's default seccomp profile,
> stops them.
> Run such a container with `--security-opt seccomp=unconfined`.

## The xrpld service

Both package managers install a systemd unit and enable it, so `xrpld` starts on boot.
Check whether it is already running:

```bash
systemctl status xrpld.service
```

The DEB packages start it immediately as well; the RPM packages do not, so start it yourself:

```bash
sudo systemctl start xrpld.service
```

### Optional: binding to privileged ports

To serve incoming API requests on port 80 or 443, grant the service the capability to bind them.
You must also update the config file's port settings.

```bash
sudo install -d -m 0755 /etc/systemd/system/xrpld.service.d
sudo tee /etc/systemd/system/xrpld.service.d/privileged-ports.conf >/dev/null <<'EOF'
[Service]
CapabilityBoundingSet=CAP_NET_BIND_SERVICE
AmbientCapabilities=CAP_NET_BIND_SERVICE
EOF
sudo systemctl daemon-reload
sudo systemctl restart xrpld.service
```
