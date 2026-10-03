"""固定原 TL 引擎使用的 Eigen 3.3.8；由 Conan 管理构建期头依赖。"""

from conan import ConanFile
from conan.tools.files import copy, get
import os


class EigenConan(ConanFile):
    name = "eigen"
    version = "3.3.8"
    package_type = "header-library"
    license = "MPL-2.0"
    homepage = "https://eigen.tuxfamily.org"
    description = "DCP 原声场求解基线使用的 Eigen 头库"

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)

    def package(self):
        copy(self, "*", src=os.path.join(self.source_folder, "Eigen"),
             dst=os.path.join(self.package_folder, "include", "Eigen"))
        copy(self, "signature_of_eigen3_matrix_library", src=self.source_folder,
             dst=os.path.join(self.package_folder, "include"))
        copy(self, "COPYING*", src=self.source_folder,
             dst=os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "Eigen3")
        self.cpp_info.set_property("cmake_target_name", "Eigen3::Eigen")
        self.cpp_info.bindirs = []
        self.cpp_info.libdirs = []
