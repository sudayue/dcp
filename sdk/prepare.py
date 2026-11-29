#!/usr/bin/env python3
"""合并 SDK 公共依赖和插件自己的声明，委托 Conan 生成独立构建所需工具链。"""
import argparse
import os
from pathlib import Path
import subprocess

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plugin", required=True, type=Path, help="插件仓库目录")
    parser.add_argument("--output", required=True, type=Path, help="依赖与工具链输出目录")
    parser.add_argument("--conan", default=os.environ.get("CONAN", "conan"), help="Conan 2 命令")
    options, arguments = parser.parse_known_args()
    plugin = options.plugin.resolve()
    if not (plugin / "conanfile.py").is_file():
        parser.error("插件目录中缺少 conanfile.py")
    output = options.output.resolve()
    recipe = output / "dcp-dependencies/conanfile.py"
    recipe.parent.mkdir(parents=True, exist_ok=True)
    dependencies = Path(__file__).resolve().parent / "conan/dependencies.py"
    recipe.write_text(
        "import runpy\nfrom conan import ConanFile\n"
        f"SDK = runpy.run_path({str(dependencies)!r})\n"
        f"PLUGIN = runpy.run_path({str(plugin / 'conanfile.py')!r})['PluginConan']\n"
        "class SdkConsumer(ConanFile):\n"
        "    settings = 'os', 'arch', 'compiler', 'build_type'\n"
        "    generators = 'CMakeDeps', 'CMakeToolchain', 'VirtualRunEnv', 'VirtualBuildEnv'\n"
        "    requires = tuple(dict.fromkeys((*SDK['REQUIRES'], *PLUGIN.requires)))\n"
        "    test_requires = SDK['TEST_REQUIRES']\n"
        "    default_options = {**SDK['DEFAULT_OPTIONS'], **PLUGIN.default_options}\n"
        "    def requirements(self):\n"
        "        for requirement in SDK['OVERRIDES']:\n"
        "            self.requires(requirement, override=True)\n"
        "    def configure(self):\n"
        "        self.settings.compiler.libcxx = SDK['LIBCXX']\n",
        encoding="utf-8"
    )
    if arguments[:1] == ["--"]:
        arguments = arguments[1:]
    return subprocess.run([options.conan, "install", str(recipe), "-of", str(output), *arguments], check=False).returncode

if __name__ == "__main__":
    raise SystemExit(main())
