import runpy
from pathlib import Path

from conan import ConanFile


def _read_version() -> str:
    """从项目根目录 VERSION 文件读取版本号"""
    version_file = Path(__file__).parent / "VERSION"
    return version_file.read_text(encoding="utf-8").strip()


DEPENDENCY_POLICY = runpy.run_path(str(Path(__file__).parent / "conan/dependencies.py"))
DCP_REQUIREMENTS = DEPENDENCY_POLICY["REQUIRES"]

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
    options = {"plugins": ["ANY"]}

    # ========== 生成器 ==========
    # CMakeDeps:     生成 find_package 所需的 *-config.cmake 文件
    # CMakeToolchain: 生成 conan_toolchain.cmake（传递 include/lib 路径给 CMake）
    # VirtualRunEnv:  生成 conanrun.sh（设置 LD_LIBRARY_PATH，供开发启动脚本使用）
    # VirtualBuildEnv: 生成 conanbuild.sh（设置 PATH 以找到 protoc 等构建工具）
    generators = "CMakeDeps", "CMakeToolchain", "VirtualRunEnv", "VirtualBuildEnv"

    # ========== 依赖声明 ==========
    requires = DCP_REQUIREMENTS

    # ========== 测试依赖（仅构建期，不进入运行时 graph）==========
    test_requires = DEPENDENCY_POLICY["TEST_REQUIRES"]

    # ========== 选项 ==========
    default_options = {
        **DEPENDENCY_POLICY["DEFAULT_OPTIONS"],
        "plugins": "",
    }

    def requirements(self):
        declared = {value.split("/", 1)[0] for value in DCP_REQUIREMENTS}
        for plugin in str(self.options.plugins).split(","):
            if not plugin:
                continue
            recipe = Path(__file__).parent / "plugins" / plugin / "conanfile.py"
            if not recipe.is_file():
                raise RuntimeError(f"所选插件 {plugin} 尚未初始化")
            for requirement in runpy.run_path(str(recipe))["PluginConan"].requires:
                name = requirement.split("/", 1)[0]
                if name not in declared:
                    self.requires(requirement)
                    declared.add(name)

        # 固定 protobuf 的传递依赖，不新增 DCP 对 Abseil 的直接业务依赖。
        for requirement in DEPENDENCY_POLICY["OVERRIDES"]:
            self.requires(requirement, override=True)

    def configure(self):
        # 由 Conan 的 libcxx 设置及生成的工具链统一维护 libstdc++11 ABI。
        self.settings.compiler.libcxx = DEPENDENCY_POLICY["LIBCXX"]
        for plugin in filter(None, str(self.options.plugins).split(",")):
            recipe = Path(__file__).parent / "plugins" / plugin / "conanfile.py"
            selected = runpy.run_path(str(recipe))["PluginConan"]
            for key, value in selected.default_options.items():
                package, option = key.rsplit(":", 1)
                setattr(self.options[package], option, value)

    def layout(self):
        # DCP 自行管理 build/debug、build/release 层级，
        # 不使用 cmake_layout，generator 直接输出到 -of 指定目录
        pass
