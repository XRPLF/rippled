<!-- cspell:words jeprof mallctl -->

# Heap profiling of xrpld with jemalloc

jemalloc can sample the allocations of a running process and write heap
profiles, which show the code paths that allocated the memory in use. Details
on heap profiling in general are available on the jemalloc site:
[Use Case: Heap Profiling](https://github.com/jemalloc/jemalloc/wiki/Use-Case:-Heap-Profiling).

Heap profiling has been tested with xrpld on Linux.

## Building xrpld for heap profiling

Heap profiling needs an `xrpld` that uses jemalloc as its memory allocator, with
jemalloc's profiler compiled in. Enable the
[`jemalloc` option](../BUILD.md#jemalloc), and also the `enable_prof` option of
the jemalloc package, which is off by default:

```bash
conan install .. --output-folder . --build missing --settings build_type=Release --options '&:jemalloc=True' --options 'jemalloc/*:enable_prof=True'
```

Then configure and build as described in [BUILD.md](../BUILD.md#build-and-test).

## Collecting heap profiles

The profiler stays inactive until it is enabled when `xrpld` starts, through
jemalloc's `MALLOC_CONF` environment variable. For example, to write a heap
profile for about every 1 GiB (2^30 bytes) of allocation activity, and another
one when `xrpld` exits:

```bash
MALLOC_CONF=prof:true,lg_prof_interval:30,prof_final:true,prof_prefix:/tmp/xrpld ./xrpld
```

`prof:true` on its own samples the allocations but never writes a profile, so
set at least one of the options that trigger a dump. The profiles are written to
files named `<prof_prefix>.<pid>.<seq>.<trigger>.heap`. The
[jemalloc manual](https://jemalloc.net/jemalloc.3.html#opt.prof) describes all
the profiling options.

Heap profiles are analysed with `jeprof`:

```bash
jeprof --text ./xrpld /tmp/xrpld.*.f.heap
```

The jemalloc package that Conan installs does not contain `jeprof`. It is part
of the jemalloc sources (`bin/jeprof`), and Linux distributions ship it with
their jemalloc development package, e.g. `libjemalloc-dev` on Debian.

## Using the jemalloc API from within the code

A build with the `jemalloc` option defines the macro `XRPL_JEMALLOC`. Use it to
guard the jemalloc header and the calls into jemalloc's API, for example to
write a heap profile at a specific point in the code.

In global scope:

    #ifdef XRPL_JEMALLOC
    #include <jemalloc/jemalloc.h>
    #endif

And later, within a function scope:

    #ifdef XRPL_JEMALLOC
    mallctl("prof.dump", NULL, NULL, NULL, 0);
    #endif
