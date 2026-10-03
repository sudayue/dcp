"""DCP 本地 NetCDF 数据读取依赖，仅启用 CDF/HDF5。"""
import os
from conan import ConanFile
from conan.tools.cmake import CMake, CMakeDeps, CMakeToolchain, cmake_layout
from conan.tools.files import copy, get

class NetcdfConan(ConanFile):
    name = "netcdf"
    version = "4.9.2"
    license = "BSD-3-Clause"
    homepage = "https://www.unidata.ucar.edu/software/netcdf/"
    package_type = "library"
    settings = "os", "arch", "compiler", "build_type"
    options = {"shared": [True, False], "fPIC": [True, False]}
    default_options = {"shared": True, "fPIC": True}

    def layout(self):
        cmake_layout(self)

    def requirements(self):
        self.requires("hdf5/1.14.6")
        self.requires("zlib/1.3.2")

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True, filename="netcdf-c-4.9.2.tar.gz")

    def generate(self):
        CMakeDeps(self).generate()
        tc = CMakeToolchain(self)
        root = self.dependencies["hdf5"].package_folder
        extension = "so" if self.dependencies["hdf5"].options.shared else "a"
        suffix = "_debug" if str(self.dependencies["hdf5"].settings.build_type) == "Debug" else ""
        tc.variables.update({
            "BUILD_SHARED_LIBS": bool(self.options.shared),
            "ENABLE_NETCDF_4": True,
            "ENABLE_HDF5": True,
            "ENABLE_DAP": False,
            "ENABLE_DAP_REMOTE_TESTS": False,
            "ENABLE_BYTERANGE": False,
            "ENABLE_NCZARR": False,
            "ENABLE_TESTS": False,
            "ENABLE_FILTER_TESTING": False,
            "BUILD_TESTING": False,
            "BUILD_UTILITIES": False,
            "ENABLE_PARALLEL4": False,
            "ENABLE_PARALLEL": False,
            "HDF5_C_LIBRARY": os.path.join(root, "lib", "libhdf5" + suffix + "." + extension),
            "HDF5_HL_LIBRARY": os.path.join(root, "lib", "libhdf5_hl" + suffix + "." + extension),
            "HDF5_INCLUDE_DIR": os.path.join(root, "include"),
        })
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        CMake(self).install()
        copy(self, "COPYRIGHT", self.source_folder, os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "netCDF")
        self.cpp_info.set_property("cmake_target_name", "netCDF::netcdf")
        self.cpp_info.libs = ["netcdf"]
        self.cpp_info.system_libs = ["dl", "m"]
