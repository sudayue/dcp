# DCP 插件 SDK

通用宿主的作者接口位于 `sdk/include/dcp/plugin/Abi.h`。构建候选插件包时可安装 `plugin_abi` 组件，
用 `find_package(DcpPluginAbi CONFIG REQUIRED)` 导入 `dcp::plugin_abi`。该目标仅提供 C 头路径。
动态库导出 `dcp_plugin_entry_v1`，宿主加载清单并持有库和实例，直至最后一份输入和结果释放。

宿主和候选运行包由 `plugin_host`、`acoustic_abi`、`model_abi` 安装组件提供。
在安装根运行 `bin/dcp_plugin_host --package=plugins/acoustic --inspect` 可核对声学发布声明。
运行实例时通过 `--config` 指定 YAML，包路径可通过 `--package` 或 YAML 的 `package` 提供。
Model 的实例仍通过 `model_dir` 指向原算法包。

## 旧可执行插件兼容

五个旧作者头位于 `sdk/legacy/include/dcp/plugin/`。兼容安装组件仍以 `<dcp/plugin/…>` 导入。

| 公开头 | 作者能力 |
|---|---|
| `Types.h` | 发布声明、编码和执行失败值 |
| `Plugin.h` | 普通计算、资源初始化和排空、可选日志 |
| `Process.h` | 进程入口、配置读取和身份查询 |
| `Workflow.h` | 按需引入的子调用、结果和回执 |
| `Input.h` | 可选的有界 JSON 解析和原文快照 |

普通计算只包含 `Plugin.h` 并链接 `dcp::plugin_api`，进程入口包含 `Process.h` 并链接
`dcp::plugin_application`。日志和输入服务按需链接其对应的窄目标。
SDK 持有配置快照、停止查询、目录访问及快照线程；作者通过领域接口发起请求。
第三方依赖从 `conan/dependencies.py` 准备，`dcp::_sdk_*` 供工具链解析静态链接闭包。

## 准备与使用

构建 SDK 并安装到干净前缀：

```sh
DCP_OFFLINE=1 ./scripts/build.sh release --sdk-only
cmake --install build/release --prefix /opt/dcp-sdk --component plugin_sdk
```

插件仓库使用 `find_package(DcpPluginSdk 2.0.0 EXACT CONFIG REQUIRED COMPONENTS author_api_v4)`
固定本次作者接口，并在 `conanfile.py` 声明自身 `PluginConan.requires` 和 `default_options`。
使用安装 SDK 合并公共依赖并生成工具链（Conan profile/lock 应与 SDK 构建相同）：

```sh
python3 /opt/dcp-sdk/share/dcp/sdk/prepare.py --plugin /work/dcp-plugin-example \
  --output /work/dcp-plugin-example/build/release -- \
  -pr:h default -pr:b default -s build_type=Release --build=missing
cmake -S /work/dcp-plugin-example -B /work/dcp-plugin-example/build/release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=/work/dcp-plugin-example/build/release/conan_toolchain.cmake \
  -DCMAKE_PREFIX_PATH=/opt/dcp-sdk
cmake --build /work/dcp-plugin-example/build/release
```

SDK 静态库和插件必须保持平台、编译器、标准库 ABI、依赖版本/选项一致；不提供跨工具链二进制兼容。
新插件单独维护 Git 仓库，用相同 SDK 入口独立构建；DCP 仅在显式选择时集成插件。
