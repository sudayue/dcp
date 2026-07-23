from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, CMakeDeps
from conan.tools.files import get, save
from conan.tools.build import check_min_cppstd
import os
import textwrap


class BrpcConan(ConanFile):
    """
    brpc 1.17.0 self-hosted Conan recipe.

    Strategy: instead of patching brpc's CMakeLists.txt to use CMakeDeps
    variable names, we generate a bridge script that loads CMakeDeps data
    files and sets the old-style variable names brpc expects. This avoids
    fragile string-replacement on brpc's source.
    """

    name = "brpc"
    version = "1.17.0"
    package_type = "shared-library"
    license = "Apache-2.0"
    url = "https://github.com/apache/brpc"
    description = "Apache bRPC - Industrial-grade RPC framework"

    settings = "os", "arch", "compiler", "build_type"

    options = {"shared": [True, False]}
    default_options = {"shared": True}

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)
        self._patch_cmake_lists()

    def _patch_cmake_lists(self):
        """Minimal patches to CMakeLists.txt: only replace find_package calls
        with CONFIG mode, and fix the protoc include path. All old-style
        variable names stay the same — they are set by a bridge script."""
        cmake_file = os.path.join(self.source_folder, "CMakeLists.txt")
        with open(cmake_file, "r") as f:
            content = f.read()

        # 1. find_package → CONFIG mode
        content = content.replace(
            "find_package(GFLAGS REQUIRED)",
            "find_package(gflags CONFIG REQUIRED)")
        content = content.replace(
            "find_package(Protobuf REQUIRED)",
            "find_package(protobuf CONFIG REQUIRED)")
        content = content.replace(
            "find_package(OpenSSL)",
            "find_package(OpenSSL CONFIG)")

        # 2. LevelDB + ZLIB
        content = content.replace(
            "find_path(LEVELDB_INCLUDE_PATH NAMES leveldb/db.h)\n"
            "find_library(LEVELDB_LIB NAMES leveldb)\n"
            'if ((NOT LEVELDB_INCLUDE_PATH) OR (NOT LEVELDB_LIB))\n'
            '    message(FATAL_ERROR "Fail to find leveldb")\n'
            "endif()",
            "find_package(leveldb CONFIG REQUIRED)\n"
            "find_package(ZLIB CONFIG REQUIRED)")

        # 3. PROTOC_LIB find_library block
        content = content.replace(
            "find_library(PROTOC_LIB NAMES protoc)\n"
            "if(NOT PROTOC_LIB)\n"
            '    message(FATAL_ERROR "Fail to find protoc lib")\n'
            "endif()",
            "# PROTOC_LIB resolved via bridge script")

        # 4. Replace bare "z)" in DYNAMIC_LIB — brpc links zlib as bare "z"
        content = content.replace(
            "    dl\n    z)",
            "    dl\n    ${ZLIB_LIBRARIES})")

        # 5. Include the bridge script before the include_directories block
        content = content.replace(
            'include_directories(\n        ${GFLAGS_INCLUDE_PATH}',
            'include("${CMAKE_BINARY_DIR}/conan_brpc_bridge.cmake")\n'
            'include_directories(\n        ${ZLIB_INCLUDE_DIR}\n'
            '        ${GFLAGS_INCLUDE_PATH}')

        with open(cmake_file, "w") as f:
            f.write(content)

    def requirements(self):
        self.requires("protobuf/3.21.12")
        self.requires("gflags/2.2.2", options={"nothreads": False})
        self.requires("openssl/3.0.14")
        self.requires("leveldb/1.23")
        self.requires("zlib/1.3.2")

    def validate(self):
        check_min_cppstd(self, "11")

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()

        tc = CMakeToolchain(self)
        tc.cache_variables["CMAKE_POLICY_VERSION_MINIMUM"] = "3.5"

        for opt in ("WITH_GLOG", "WITH_THRIFT", "WITH_SNAPPY", "WITH_RDMA",
                     "WITH_MESALINK", "WITH_BORINGSSL", "WITH_BTHREAD_TRACER",
                     "WITH_DEBUG_BTHREAD_SCHE_SAFETY", "WITH_DEBUG_LOCK", "WITH_ASAN"):
            tc.variables[opt] = "OFF"
        tc.variables["WITH_DEBUG_SYMBOLS"] = "ON"
        tc.variables["BUILD_UNIT_TESTS"] = "OFF"
        tc.variables["BUILD_BRPC_TOOLS"] = "OFF"
        tc.variables["CMAKE_CXX_STANDARD"] = "11"
        tc.variables["CMAKE_POSITION_INDEPENDENT_CODE"] = "ON"

        # LevelDB's transitive deps (crc32c, snappy) are in separate Conan
        # packages. When linking protoc-gen-mcpack, the linker needs to find
        # libcrc32c.so and libsnappy.so that libleveldb.so links against.
        # These are NOT direct deps of brpc, so CMakeDeps won't generate
        # config files for them. We resolve their lib dirs from the Conan
        # dependency graph and add -rpath-link flags.
        extra_rpath = []
        for dep_name in ("crc32c", "snappy"):
            try:
                dep = self.dependencies.host[dep_name]
                extra_rpath.append(str(dep.cpp_info.aggregated_components().libdirs[0]))
            except (KeyError, IndexError):
                pass
        if extra_rpath:
            rpath_flags = " ".join(f"-Wl,-rpath-link,{d}" for d in extra_rpath)
            tc.cache_variables["CMAKE_EXE_LINKER_FLAGS"] = rpath_flags
            tc.cache_variables["CMAKE_SHARED_LINKER_FLAGS"] = rpath_flags

        tc.generate()

        # Generate bridge script that maps CMakeDeps data variables
        # to the old-style variable names brpc expects.
        # This runs after CMakeDeps config files have been loaded.
        bridge = textwrap.dedent("""\
            # Generated by brpc Conan recipe — bridges CMakeDeps targets → brpc old-style vars
            # 库：直接用 CMake target 名（进入 target_link_libraries 自动解析 so 路径）
            # include 目录：用 CMakeDeps 生成的路径变量（字符串，protoc -I 可安全拼接）
            if(CMAKE_BUILD_TYPE MATCHES "Debug")
                set(_dcp_suffix "_DEBUG")
            else()
                set(_dcp_suffix "_RELEASE")
            endif()
            set(GFLAGS_INCLUDE_PATH "${gflags_INCLUDE_DIRS${_dcp_suffix}}")
            set(GFLAGS_LIBRARY "gflags::gflags")
            set(PROTOBUF_INCLUDE_DIRS "${protobuf_INCLUDE_DIRS${_dcp_suffix}}")
            set(PROTOBUF_INCLUDE_DIR "${protobuf_INCLUDE_DIRS${_dcp_suffix}}")
            set(PROTOBUF_LIBRARIES "protobuf::libprotobuf")
            set(PROTOC_LIB "protobuf::libprotoc")
            set(PROTOBUF_PROTOC_EXECUTABLE "${protobuf_BIN_DIRS${_dcp_suffix}}/protoc")
            set(OPENSSL_INCLUDE_DIR "${openssl_INCLUDE_DIRS${_dcp_suffix}}")
            set(OPENSSL_SSL_LIBRARY "OpenSSL::SSL")
            set(OPENSSL_CRYPTO_LIBRARY "OpenSSL::Crypto")
            set(LEVELDB_INCLUDE_PATH "${leveldb_INCLUDE_DIRS${_dcp_suffix}}")
            set(LEVELDB_LIB "leveldb::leveldb")
            set(ZLIB_LIBRARIES "ZLIB::ZLIB")
            set(ZLIB_INCLUDE_DIR "${zlib_INCLUDE_DIRS${_dcp_suffix}}")
        """)
        save(self, os.path.join(self.build_folder, "conan_brpc_bridge.cmake"), bridge)

    def build(self):
        for subdir in ("", "brpc", "brpc/policy"):
            os.makedirs(os.path.join(self.build_folder, "output", "include", subdir),
                       exist_ok=True)

        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()

        # DCP 同时使用两种 include 模式：
        #   #include <butil/logging.h>         → 需要 include/butil/...
        #   #include <brpc/json2pb/...>        → 需要 include/brpc/json2pb/...
        # brpc 安装后 json2pb/butil/ 等只在 include/ 顶层，复制一份到 include/brpc/ 下
        import shutil
        pkg_include = os.path.join(self.package_folder, "include")
        brpc_include = os.path.join(pkg_include, "brpc")
        for d in ("bthread", "butil", "bvar", "json2pb", "mcpack2pb"):
            src = os.path.join(pkg_include, d)
            dst = os.path.join(brpc_include, d)
            if os.path.isdir(src) and not os.path.exists(dst):
                shutil.copytree(src, dst)

    def package_info(self):
        self.cpp_info.libs = ["brpc"]
        self.cpp_info.requires = [
            "protobuf::libprotobuf", "gflags::gflags",
            "openssl::ssl", "openssl::crypto",
            "leveldb::leveldb", "zlib::zlib",
        ]
        self.cpp_info.includedirs = ["include"]
