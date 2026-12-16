<!-- cspell:words mallctl -->

# Memory allocator

By default `xrpld` allocates memory with the allocator of the C library. With
the `jemalloc` option it uses [`jemalloc`](https://jemalloc.net) instead.
`jemalloc` is linked statically into `xrpld` and into the test and benchmark
binaries, where it replaces `malloc`, `free` and the C++ `new` and `delete`
operators, so the binaries need no additional library at run time.

## When to use jemalloc

`jemalloc` is designed to limit memory fragmentation and to scale with the
number of threads. Both matter to `xrpld`, a long-running server in which many
threads allocate and free memory. `jemalloc` can also
[profile the heap](#heap-profiling), which shows where the memory in use was
allocated.

Whether `jemalloc` improves on the system allocator depends on the workload,
so compare the memory usage and the performance of `xrpld` with both allocators
before relying on it. CI builds and tests `xrpld` only with the system
allocator.

## Building xrpld with jemalloc

Enable the option when installing the dependencies. Conan then also installs
`jemalloc` and turns the option on in CMake through the toolchain file it
generates:

```bash
conan install .. --output-folder . --build missing --settings build_type=${BUILD_TYPE} --options '&:jemalloc=True'
```

`${BUILD_TYPE}` stands for the build type, `Release` or `Debug`.

Then configure and build as described in
[BUILD.md](../BUILD.md#build-and-test). When the option is in effect, CMake
prints `Using jemalloc as the memory allocator`. A build directory that was
already configured keeps the value CMake cached for it, so either start from a
clean build directory or pass `-Djemalloc=ON` (or `-Djemalloc=OFF`) to CMake as
well.

## Differences from the default build

A build with `jemalloc` differs from the default build in these ways:

- `xrpld` does not trim the heap after its cache sweeps. On Linux the default
  build asks glibc to return free heap memory to the operating system
  (`malloc_trim`), which cannot reach the memory that `jemalloc` manages.
  `jemalloc` returns unused memory on its own, and can be tuned at run time
  through the [`MALLOC_CONF`](https://jemalloc.net/jemalloc.3.html#tuning)
  environment variable (`JE_MALLOC_CONF` on macOS).
- It cannot be combined with [sanitizers](./build/sanitizers.md), which
  intercept the system allocator. CMake rejects the combination.

## Heap profiling

`jemalloc` can sample the allocations of a running process and write heap
profiles, which show the code paths that allocated the memory in use. Details
on heap profiling in general are available on the `jemalloc` site:
[Use Case: Heap Profiling](https://github.com/jemalloc/jemalloc/wiki/Use-Case:-Heap-Profiling).

### Building xrpld for heap profiling

Heap profiling needs an `xrpld` that uses `jemalloc` as its memory allocator,
with `jemalloc`'s profiler compiled in. Enable the `jemalloc` option, and also
the `enable_prof` option of the `jemalloc` package, which is off by default:
append `--options 'jemalloc/*:enable_prof=True'` to the `conan install` command
[above](#building-xrpld-with-jemalloc).

Then configure and build as described in [BUILD.md](../BUILD.md#build-and-test).

### Collecting heap profiles

To enable heap profiling, set `MALLOC_CONF` when starting `xrpld`. On macOS,
use `JE_MALLOC_CONF` instead because `jemalloc` is built with the `je_` prefix.

This example writes a heap profile for about every 1 GiB (2^30 bytes) of
allocation activity and another when `xrpld` exits:

```bash
MALLOC_CONF=prof:true,lg_prof_interval:30,prof_final:true,prof_prefix:/tmp/xrpld ./xrpld
```

`prof:true` on its own samples the allocations but never writes a profile, so
set at least one of the options that trigger a dump. The profiles are written to
files named `<prof_prefix>.<pid>.<seq>.<trigger>.heap`. The
[`jemalloc` manual](https://jemalloc.net/jemalloc.3.html#opt.prof) describes all
the profiling options.

Heap profiles are analysed with `jeprof`:

```bash
jeprof --text ./xrpld /tmp/xrpld.*.f.heap
```

The [Nix development shell](./build/nix.md) provides `jeprof`.

### Using the jemalloc API from within the code

A build with the `jemalloc` option defines the macro `XRPL_JEMALLOC`. Use it to
guard the `jemalloc` header and the calls into `jemalloc`'s API, for example to
write a heap profile at a specific point in the code.

In global scope:

    #ifdef XRPL_JEMALLOC
    #include <jemalloc/jemalloc.h>
    #endif

And later, within a function scope:

    #ifdef XRPL_JEMALLOC
    mallctl("prof.dump", NULL, NULL, NULL, 0);
    #endif
