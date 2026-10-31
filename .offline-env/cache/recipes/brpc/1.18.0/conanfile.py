from conan import ConanFile
from conan.errors import ConanException, ConanInvalidConfiguration
from conan.tools.cmake import CMake, CMakeToolchain, CMakeDeps
from conan.tools.files import get, save, patch
from conan.tools.build import check_min_cppstd
import os
import textwrap


class BrpcConan(ConanFile):
    """
    brpc 1.18.0 本地 Conan recipe。

    适配上游 CMake，并修正 HTTP 服务端渐进接收的逐请求状态和响应后关闭。
    桥接脚本把 CMakeDeps 目标和路径提供给上游保留的变量接口。
    """

    name = "brpc"
    version = "1.18.0"
    package_type = "shared-library"
    license = "Apache-2.0"
    url = "https://github.com/apache/brpc"
    description = "Apache bRPC - Industrial-grade RPC framework"

    exports_sources = "patches/*.patch"

    settings = "os", "arch", "compiler", "build_type"

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)
        self._patch_cmake_lists()
        patch(self, patch_file="patches/http-server-connections.patch")

    def _patch_cmake_lists(self):
        """只修补 CMake；上游锚点变化时明确失败，避免静默使用系统库。"""
        cmake_file = os.path.join(self.source_folder, "CMakeLists.txt")
        with open(cmake_file, "r") as f:
            content = f.read()

        replacements = [
            ("find_package(GFLAGS REQUIRED)", "find_package(gflags CONFIG REQUIRED)"),
            ("find_package(Protobuf REQUIRED)", "find_package(protobuf CONFIG REQUIRED)"),
            ("find_package(ZLIB REQUIRED)", "find_package(ZLIB CONFIG REQUIRED)"),
            ("find_package(OpenSSL REQUIRED)", "find_package(OpenSSL CONFIG REQUIRED)"),
            (
                "find_path(LEVELDB_INCLUDE_PATH NAMES leveldb/db.h)\n"
                "find_library(LEVELDB_LIB NAMES leveldb)\n"
                'if ((NOT LEVELDB_INCLUDE_PATH) OR (NOT LEVELDB_LIB))\n'
                '    message(FATAL_ERROR "Fail to find leveldb")\n'
                "endif()",
                "find_package(leveldb CONFIG REQUIRED)"
            ),
            (
                "find_library(PROTOC_LIB NAMES protoc)\n"
                "if(NOT PROTOC_LIB)\n"
                '    message(FATAL_ERROR "Fail to find protoc lib")\n'
                "endif()",
                "# protoc 库由 Conan 桥接脚本提供。"
            ),
            (
                'list(APPEND BRPC_COMMON_INCLUDE_DIRS\n    ${GFLAGS_INCLUDE_PATH}',
                'include("${CMAKE_BINARY_DIR}/conan_brpc_bridge.cmake")\n'
                'list(APPEND BRPC_COMMON_INCLUDE_DIRS\n'
                '    ${ZLIB_INCLUDE_DIR}\n'
                '    ${OPENSSL_INCLUDE_DIR}\n'
                '    ${GFLAGS_INCLUDE_PATH}'
            ),
            (
                "target_include_directories(brpc_common_config INTERFACE ${BRPC_COMMON_INCLUDE_DIRS})",
                "target_include_directories(brpc_common_config INTERFACE ${BRPC_COMMON_INCLUDE_DIRS})\n"
                "# 对象目标也消费 protobuf 公共头及其必要的传递依赖。\n"
                "target_link_libraries(brpc_common_config INTERFACE protobuf::libprotobuf)"
            ),
        ]
        for original, replacement in replacements:
            if content.count(original) != 1:
                raise ConanException("brpc CMake 适配入口不匹配：" + original.splitlines()[0])
            content = content.replace(original, replacement, 1)

        with open(cmake_file, "w") as f:
            f.write(content)

    def requirements(self):
        self.requires("protobuf/6.33.5")
        self.requires("gflags/2.2.2", options={"nothreads": False})
        self.requires("openssl/3.0.14")
        self.requires("leveldb/1.23")
        self.requires("zlib/1.3.2")

    def validate(self):
        check_min_cppstd(self, "17")
        protobuf_cppstd = self.dependencies.host["protobuf"].info.settings.compiler.cppstd
        if protobuf_cppstd != self.settings.compiler.cppstd:
            raise ConanInvalidConfiguration("brpc 与 protobuf 必须使用相同的 compiler.cppstd 设置")

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()

        tc = CMakeToolchain(self)
        tc.cache_variables["CMAKE_POLICY_VERSION_MINIMUM"] = "3.5"
        # package_type 固定为共享库；不依赖已移除的重复 shared 选项。
        tc.variables["BUILD_SHARED_LIBS"] = "ON"

        for opt in ("WITH_GLOG", "WITH_THRIFT", "WITH_SNAPPY", "WITH_RDMA",
                     "WITH_MESALINK", "WITH_BORINGSSL", "WITH_BTHREAD_TRACER",
                     "WITH_DEBUG_BTHREAD_SCHE_SAFETY", "WITH_DEBUG_LOCK", "WITH_ASAN"):
            tc.variables[opt] = "OFF"
        tc.variables["WITH_DEBUG_SYMBOLS"] = "ON"
        tc.variables["BUILD_UNIT_TESTS"] = "OFF"
        tc.variables["BUILD_BRPC_TOOLS"] = "OFF"
        # CMakeToolchain 根据 compiler.cppstd 生成标准及扩展开关，配方不再覆盖。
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
        if self.settings.os == "Linux" and not os.path.isfile(
                os.path.join(self.package_folder, "lib", "libbrpc.so")):
            raise ConanException("brpc 共享库构建未产出 libbrpc.so")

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
