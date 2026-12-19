# cspell:words includedirs
import os
import re
from typing import ClassVar

from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.env import Environment

from conan import ConanFile

DEV_VERSION = "0.0.0-dev"


class Xrpl(ConanFile):
    name = "xrpl"

    license = "ISC"
    author = "John Freeman <jfreeman@ripple.com>"
    url = "https://github.com/xrplf/xrpld"
    description = "The XRP Ledger"
    settings = "os", "compiler", "build_type", "arch"
    options: ClassVar[dict[str, list[bool]]] = {
        "assertions": [True, False],
        "benchmark": [True, False],
        "coverage": [True, False],
        "fPIC": [True, False],
        "jemalloc": [True, False],
        "rocksdb": [True, False],
        "shared": [True, False],
        "static": [True, False],
        "tests": [True, False],
        "unity": [True, False],
        "xrpld": [True, False],
    }

    requires: ClassVar[list[str]] = [
        "corrosion/0.6.1",
        "ed25519/2015.03",
        "fast_float/8.4.0",
        "grpc/1.86.0",
        "nudb/2.0.9",
        "openssl/4.1.1",
        "soci/4.1.4",
        "zlib/1.4",
    ]

    test_requires: ClassVar[list[str]] = [
        "gtest/1.18.0",
    ]

    tool_requires: ClassVar[list[str]] = [
        "grpc/<host_version>",
        "protobuf/<host_version>",
    ]

    default_options: ClassVar[dict[str, bool | int | str]] = {
        "assertions": False,
        "benchmark": True,
        "coverage": False,
        "fPIC": True,
        "jemalloc": False,
        "rocksdb": True,
        "shared": False,
        "static": True,
        "tests": False,
        "unity": False,
        "xrpld": False,
        "boost/*:without_cobalt": True,
        "boost/*:without_coroutine": True,
        "date/*:header_only": True,
        "grpc/*:secure": True,
        "grpc/*:csharp_plugin": False,
        "grpc/*:node_plugin": False,
        "grpc/*:objective_c_plugin": False,
        "grpc/*:php_plugin": False,
        "grpc/*:python_plugin": False,
        "grpc/*:ruby_plugin": False,
        # The OpenSSL 4 recipe takes the protocols to disable and the security
        # level as Configure arguments. OpenSSL 4 no longer has SSLv3. Level 2
        # is the OpenSSL 4 default, but it is set explicitly because level 3
        # rejects the 2048-bit RSA keys of the self-signed peer certificates.
        "openssl/*:extra_build_opts": ",".join(
            [
                "no-dtls",
                "no-tls1",
                "no-tls1_1",
                "-DOPENSSL_TLS_SECURITY_LEVEL=2",
                # MemorySanitizer cannot see the memory that the assembly writes.
                *(["no-asm"] if "memory" in os.getenv("SANITIZERS", "") else []),
            ]
        ),
        "rocksdb/*:use_rtti": True,
        "rocksdb/*:with_lz4": True,
        "rocksdb/*:with_snappy": True,
        "soci/*:with_sqlite3": True,
        "soci/*:with_boost": True,
        "xrpl-rpc-spec/*:server": "xrpld",
    }

    # default_options only reach the host context;
    # give tool_requires (and their dependencies) the same dependency options.
    default_build_options: ClassVar[dict[str, bool | int | str]] = {
        k: v for k, v in default_options.items() if "/" in k
    }

    def set_version(self):
        self.version = self.version or DEV_VERSION

    def configure(self):
        """Set the dependency options that depend on the settings or on our own options."""
        if self.settings.compiler == "apple-clang":
            self.options["boost"].visibility = "global"
        if self.settings.os == "Macos":
            # Without a prefix, jemalloc replaces malloc only in our own code on macOS, so memory
            # that a system library allocates gets freed by jemalloc. With a prefix, jemalloc
            # registers as the default malloc zone and serves the whole process, RocksDB
            # included. RocksDB's own jemalloc support does not compile with a prefix.
            self.options["jemalloc"].prefix = "je_"
        else:
            # RocksDB uses jemalloc only when we do.
            self.options["rocksdb"].with_jemalloc = self.options.jemalloc

    def requirements(self):
        if self.options.benchmark:
            self.requires("benchmark/1.10.0")
        self.requires("boost/1.91.0", force=True, transitive_headers=True)
        self.requires("date/3.0.5", transitive_headers=True)
        if self.options.jemalloc:
            # Forced, as the RocksDB recipe requires an older jemalloc.
            self.requires("jemalloc/5.4.0", force=True)
        self.requires("lz4/1.11.1", force=True)
        self.requires("mpt-crypto/1.0.5", transitive_headers=True)
        self.requires("protobuf/7.36.2", force=True)
        if self.options.rocksdb:
            self.requires("rocksdb/11.1.1")
        self.requires("secp256k1/0.8.0", transitive_headers=True)
        self.requires("sqlite3/3.54.1", force=True)
        # Only the xrpld executable uses it, not libxrpl. Keep it private, so
        # libxrpl consumers neither get it nor conflict with their own version.
        self.requires("xrpl-rpc-spec/0.1.30", visible=False)
        self.requires("xxhash/0.8.4", transitive_headers=True)

    exports_sources = (
        "bin/nix/default-loader-path.sh",
        "CMakeLists.txt",
        "cfg/*",
        "cmake/*",
        "codegen/*",
        "external/*",
        "include/*",
        "sanitizers/suppressions/*",
        "src/*",
    )

    def layout(self):
        cmake_layout(self)
        # Fix this setting to follow the default introduced in Conan 1.48
        # to align with our build instructions.
        self.folders.generators = "build/generators"

    generators = "CMakeDeps"

    def generate(self):
        # The sources in the Conan cache have no git history, so the version
        # comes from the reference, unless it is not one, like 'develop'.
        if not os.path.exists(os.path.join(self.source_folder, ".git")):
            version = str(self.version)
            env = Environment()
            env.define(
                "FORCE_XRPLD_VERSION",
                version if re.match(r"\d+\.\d+\.\d+", version) else DEV_VERSION,
            )
            env.vars(self).save_script("xrpld_version")

        tc = CMakeToolchain(self)
        tc.variables["tests"] = self.options.tests
        tc.variables["benchmark"] = self.options.benchmark
        tc.variables["assert"] = self.options.assertions
        tc.variables["coverage"] = self.options.coverage
        tc.variables["jemalloc"] = self.options.jemalloc
        tc.variables["rocksdb"] = self.options.rocksdb
        tc.variables["BUILD_SHARED_LIBS"] = self.options.shared
        tc.variables["static"] = self.options.static
        tc.variables["unity"] = self.options.unity
        tc.variables["xrpld"] = self.options.xrpld
        # The include folders of the dependencies, for the sanitizer ignore list.
        tc.variables["DEPENDENCY_INCLUDE_DIRS"] = ";".join(
            include_dir.replace("\\", "/")
            for dep in self.dependencies.filter({"build": False}).values()
            for include_dir in dep.cpp_info.aggregated_components().includedirs
        )
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.verbose = True
        cmake.configure()
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.verbose = True
        cmake.install()

    def package_info(self):
        libxrpl = self.cpp_info.components["libxrpl"]
        libxrpl.libs = [
            "xrpl",
            "xrpl.libpb",
        ]
        # TODO: Fix the protobufs to include each other relative to
        # `include/`, not `include/xrpl/proto/`.
        libxrpl.includedirs = ["include", "include/xrpl/proto"]
        libxrpl.requires = [
            "boost::headers",
            "boost::chrono",
            "boost::container",
            "boost::context",
            "boost::date_time",
            "boost::filesystem",
            "boost::json",
            "boost::program_options",
            "boost::process",
            "boost::regex",
            "boost::thread",
            "date::date",
            "ed25519::ed25519",
            "fast_float::fast_float",
            "grpc::grpc++",
            "lz4::lz4",
            "mpt-crypto::mpt-crypto",
            "nudb::nudb",
            "openssl::crypto",
            "protobuf::libprotobuf",
            "soci::soci",
            "secp256k1::secp256k1",
            "sqlite3::sqlite",
            "xxhash::xxhash",
            "zlib::zlib",
        ]
        if self.options.jemalloc:
            libxrpl.requires.append("jemalloc::jemalloc")
        if self.options.rocksdb:
            libxrpl.requires.append("rocksdb::librocksdb")
