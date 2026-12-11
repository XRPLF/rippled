import os

from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.cmake import CMake, CMakeDeps, CMakeToolchain, cmake_layout
from conan.tools.files import copy, patch, unzip
from conan.tools.scm import Git

required_conan_version = ">=2.0.0"


class LetherConan(ConanFile):
    name = "lether"
    # The port commit; `conan export external/lether` needs no --version.
    version = "e873392"
    description = (
        "Lattice proofs of the confidential MPT relations (Send, refresh, "
        "ConvertBack, Clawback, key registration) from a port of the Lether "
        "artifact (eprint 2026/076), with the ciphertext arithmetic around them."
    )
    license = "MIT"
    homepage = "https://github.com/XRPLF/lether"
    topics = ("lattice", "zero-knowledge", "confidential-transfer", "post-quantum")
    package_type = "static-library"
    settings = "os", "arch", "compiler", "build_type"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}

    def config_options(self):
        if self.settings.os == "Windows":
            del self.options.fPIC

    def configure(self):
        # A C library: the C++ settings do not change the binary.
        self.settings.rm_safe("compiler.cppstd")
        self.settings.rm_safe("compiler.libcxx")

    def validate(self):
        # The library uses __int128, which MSVC does not have.
        if self.settings.compiler == "msvc":
            raise ConanInvalidConfiguration("lether needs GCC or Clang")

    def requirements(self):
        self.requires("gmp/6.3.0")
        self.requires("mpfr/4.2.1")

    def layout(self):
        cmake_layout(self, src_folder="src")

    def source(self):
        data = self.conan_data["sources"][self.version]
        git = Git(self)
        git.clone(url=data["url"], target=".")
        git.checkout(commit=data["commit"])

    def generate(self):
        CMakeToolchain(self).generate()
        CMakeDeps(self).generate()

    def build(self):
        # Lether's CMakeLists.txt applies falcon.patch with the `patch` program
        # unless the patched Falcon tree is already in the build folder; the
        # CI image has no `patch`, so apply it here in Python first.
        falcon = os.path.join(self.build_folder, "Falcon-impl-20211101")
        if not os.path.exists(os.path.join(falcon, "falcon.c")):
            unzip(
                self,
                os.path.join(
                    self.source_folder, "third_party", "Falcon-impl-20211101.zip"
                ),
                destination=self.build_folder,
            )
            patch(
                self,
                patch_file=os.path.join(self.source_folder, "src", "falcon.patch"),
                base_path=falcon,
                strip=1,
            )
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(
            self,
            "LICENSE",
            src=self.source_folder,
            dst=os.path.join(self.package_folder, "licenses"),
        )
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        self.cpp_info.libs = ["lether"]
        self.cpp_info.requires = ["gmp::libgmp", "mpfr::mpfr"]
        if self.settings.os in ["Linux", "FreeBSD"]:
            self.cpp_info.system_libs = ["m"]
        self.cpp_info.set_property("cmake_file_name", "lether")
        self.cpp_info.set_property("cmake_target_name", "lether::lether")
