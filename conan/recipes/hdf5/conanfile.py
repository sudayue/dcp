"""DCP 的 HDF5 C/HL 依赖；关闭远程协议与额外语言绑定。"""
import os
from conan import ConanFile
from conan.tools.cmake import CMake, CMakeDeps, CMakeToolchain, cmake_layout
from conan.tools.files import copy, get

class Hdf5Conan(ConanFile):
    name = "hdf5"
    version = "1.14.6"
    license = "BSD-3-Clause"
    homepage = "https://www.hdfgroup.org/"
    package_type = "library"
    settings = "os", "arch", "compiler", "build_type"
    options = {"shared": [True, False], "fPIC": [True, False]}
    default_options = {"shared": True, "fPIC": True}

    def layout(self):
        cmake_layout(self)

    def requirements(self):
        self.requires("zlib/1.3.2")

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)

    def generate(self):
        CMakeDeps(self).generate()
        tc = CMakeToolchain(self)
        tc.variables.update({
            "BUILD_SHARED_LIBS": bool(self.options.shared),
            "BUILD_STATIC_LIBS": not bool(self.options.shared),
            "BUILD_TESTING": False,
            "HDF5_BUILD_EXAMPLES": False,
            "HDF5_BUILD_TOOLS": False,
            "HDF5_BUILD_CPP_LIB": False,
            "HDF5_BUILD_FORTRAN": False,
            "HDF5_BUILD_JAVA": False,
            "HDF5_BUILD_HL_LIB": True,
            "HDF5_ENABLE_Z_LIB_SUPPORT": True,
            "HDF5_ENABLE_SZIP_SUPPORT": False,
            "HDF5_ENABLE_PARALLEL": False,
            "HDF5_ENABLE_THREADSAFE": False,
            "HDF5_BUILD_GENERATORS": False,
            "HDF5_NO_PACKAGES": True,
            "HDF5_EXTERNALLY_CONFIGURED": True,
            "HDF5_ENABLE_WARNINGS": False,
        })
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure(build_script_folder=os.path.join(self.source_folder, "hdf5-1.14.6"))
        cmake.build()

    def package(self):
        CMake(self).install()
        copy(self, "COPYING", os.path.join(self.source_folder, "hdf5-1.14.6"), os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "HDF5")
        self.cpp_info.set_property("cmake_target_name", "HDF5::HDF5")
        suffix = "_debug" if str(self.settings.build_type) == "Debug" else ""
        self.cpp_info.libs = ["hdf5_hl" + suffix, "hdf5" + suffix]
        self.cpp_info.system_libs = ["dl", "m", "pthread"]
