from pathlib import Path

from conan import ConanFile


def _read_version() -> str:
    """从项目根目录 VERSION 文件读取版本号"""
    version_file = Path(__file__).parent / "VERSION"
    return version_file.read_text(encoding="utf-8").strip()


class DcpConan(ConanFile):
    """
    DCP 消费者 Conanfile

    本文件只声明 DCP 编译/运行所需的第三方依赖，不构建 DCP 自身。
    DCP 由 CMake 构建，Conan 负责提供依赖包的 include/lib 路径。

    使用方式：
        conan install . -of build/<build_type> --build=missing
        cmake -S . -B build/<build_type> \
            -DCMAKE_TOOLCHAIN_FILE=build/<build_type>/conan_toolchain.cmake \
            -DDCP_USE_CONAN=ON -G Ninja
    """

    name = "dcp"
    version = _read_version()
    package_type = "application"

    settings = "os", "arch", "compiler", "build_type"

    # ========== 生成器 ==========
    # CMakeDeps:     生成 find_package 所需的 *-config.cmake 文件
    # CMakeToolchain: 生成 conan_toolchain.cmake（传递 include/lib 路径给 CMake）
    # VirtualRunEnv:  生成 conanrun.sh（设置 LD_LIBRARY_PATH，供开发启动脚本使用）
    # VirtualBuildEnv: 生成 conanbuild.sh（设置 PATH 以找到 protoc 等构建工具）
    generators = "CMakeDeps", "CMakeToolchain", "VirtualRunEnv", "VirtualBuildEnv"

    # ========== 依赖声明 ==========
    requires = (
        "brpc/1.18.0",
        "eigen/3.3.8",       # fastAfModel/Bellhop 固定原核使用的头库
        "protobuf/6.33.5",
        "gflags/2.2.2",
        "openssl/3.0.14",     # 3.0.x ABI 兼容，soname libssl.so.3 不变
        "leveldb/1.23",
        "yaml-cpp/0.8.0",
        "zlib/1.3.2",
        "nlohmann_json/3.12.0",
        "tinycbor/0.6.0",    # 独立声学输出及消费者使用标准CBOR，不进入原核求解目标
        "spdlog/1.14.0",
        "sqlite3/3.45.0",
        "stduuid/1.2.3",        # UUID 生成（仅用于 src/infra/identity/Uuid.cpp）
    )

    # ========== 测试依赖（仅构建期，不进入运行时 graph）==========
    test_requires = (
        "gtest/1.14.0",
    )

    # ========== 选项 ==========
    default_options = {
        "*/*:shared": True,                       # 默认动态链接；Abseil 静态合入消费者
        "tinycbor/*:shared": False,
        "tinycbor/*:fPIC": True,
        "abseil/*:shared": False,
        "abseil/*:fPIC": True,                   # 静态对象也会链接进 protobuf/brpc 共享库
        "gflags/*:nothreads": False,              # brpc 需要标准版 libgflags.so
        "leveldb/*:with_crc32c": False,           # brpc 不需要 LevelDB 压缩校验
        "leveldb/*:with_snappy": False,           # brpc 不需要 LevelDB 块压缩
    }

    def requirements(self):
        # 固定 protobuf 的传递依赖，不新增 DCP 对 Abseil 的直接业务依赖。
        self.requires("abseil/20260107.1", override=True)

    def configure(self):
        # 由 Conan 的 libcxx 设置及生成的工具链统一维护 libstdc++11 ABI。
        self.settings.compiler.libcxx = "libstdc++11"

    def layout(self):
        # DCP 自行管理 build/debug、build/release 层级，
        # 不使用 cmake_layout，generator 直接输出到 -of 指定目录
        pass
