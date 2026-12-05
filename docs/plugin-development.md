# 独立插件开发

DCP 维护公共框架和 SDK；每个具体插件由独立仓库维护。当前两个本地仓库位于 DCP 同级，
分别为 dcp-plugin-acoustic 和 dcp-plugin-model；DCP 的 plugins/acoustic、plugins/model 是其 submodule 检出。

## DCP 源码集成

~~~bash
git -c protocol.file.allow=always submodule update --init plugins/acoustic plugins/model
DCP_OFFLINE=1 ./scripts/build.sh release --plugins acoustic,model
~~~

本地文件协议只在该命令生效，不修改全局 Git 配置。普通核心构建不初始化插件，也不自动访问网络。
可用 `--plugins model` 或 `--plugins acoustic` 选择单个插件。显式选中但未初始化时立即报错。
CMake 对应参数是 `-DDCP_PLUGINS='acoustic;model'`；`DCP_BUILD_PLATFORM=OFF` 可关闭 Platform。

各仓库保留独立历史和版本。通过 `git -C plugins/acoustic switch -c <分支>` 在 submodule 中开发，
先在插件仓库提交，再更新主仓库 gitlink。独立仓库和 submodule 检出是两份工作树，修改不会自动同步。
接入正式托管后使用 `git submodule set-url plugins/acoustic <URL>` 和 `git submodule sync` 更新来源；
本次未设置远端、未推送。主仓库历史不因插件提取而改写。

## 通用宿主的 ABI 插件包

ABI 作者入口为 `dcp::plugin_abi`，只安装 `Abi.h`。动态库发布时随包提供插件清单和业务配置：

~~~text
<插件包>/
  plugin.json
  config/plugin.json
  lib/<插件动态库>.so
~~~

`plugin.json` 声明 ABI、架构、动态库路径与 `configuration` 配置路径。插件仓库维护 `config/plugin.json`，
CMake 在构建树和安装目录中保留相同的布局。业务默认值由包提供，实例 YAML 的 `plugin_config` 可覆盖，
包内配置与实例 YAML 都是部署描述的输入。完整字段及调用方式见 [SDK 说明](../sdk/README.md)。

## 独立构建

先安装 ABI 头和 CMake 导出。插件仓库用自身的 `conanfile.py` 准备依赖，并通过
`CMAKE_PREFIX_PATH` 指向 SDK。

~~~bash
DCP_OFFLINE=1 ./scripts/build.sh release --sdk-only
cmake --install build/release --prefix /tmp/dcp-plugin-sdk --component plugin_abi

# 在插件仓库执行，使用本机可用的 Conan profile。
conan install . -of build/release -s build_type=Release --build=missing
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=build/release/conan_toolchain.cmake -DCMAKE_PREFIX_PATH=/tmp/dcp-plugin-sdk
cmake --build build/release
~~~

~~~cmake
find_package(DcpPluginAbi CONFIG REQUIRED)
add_library(dcp_plugin_example MODULE src/ExamplePlugin.cpp)
target_link_libraries(dcp_plugin_example PRIVATE dcp::plugin_abi)
~~~

动态库导出 `dcp_plugin_entry_v1`，并实现创建、发布描述、执行和销毁。实例 YAML 管理端点和实例名，
插件只解析合并后的业务配置。宿主处理 CLI、身份、日志、登记、通信及资源停止。
算法及配置测试随插件维护。框架内部和跨 Platform 场景通过 DCP 联合构建验证。

## 新插件与交付边界

新插件建立自己的 Git 仓库，提供 VERSION、CMakeLists.txt、conanfile.py 及 cmake/Modules.cmake，
按现有模块职责格式登记自己的 src 文件；以 plugins/<名称>/src/ 为联合构建文件归属路径。
DCP 增加一个 submodule 后即可通过 DCP_PLUGINS 显式选择。依赖由所选插件 recipe 合并，
测试自行提供 test/CMakeLists.txt；联合测试可使用现有 dcp_add_gtest/dcp_add_script_test 助手。

逻辑身份、操作及编码遵循现有合同，运行后向 execution/combined 登记。Model 包继续使用
model_info.json + lib/，无需为了新增模型复制宿主。现有静态身份规则不变。

本次保留 acoustic/model/platform 全量包及部署机制；生成全量包必须显式构建两个正式插件。
新插件的产品安装支持需作为后续明确任务接入，不把目录存在自动解释为生产安装授权。


## SDK 维护边界

`sdk/CMakeLists.txt` 维护 ABI 头的安装和导出，`sdk/include/dcp/plugin/Abi.h` 定义作者接口。
框架的内部 C++ 类型随宿主构建。作者通过 C 函数表传递执行所需的业务数据和可选能力，
不包含框架内部头。两种外部 Model 算法调用约定由 Model 插件维护。
