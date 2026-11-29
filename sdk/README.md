# DCP 插件 SDK

固定维护入口为 DCP 仓库的 `sdk/`。这里维护安装包、公共依赖和消费指南；作者头文件仍在
`src/plugins/framework/api/`、共享业务值在 `src/contracts/` 单一维护，宿主实现不复制到 SDK。

- 算法库不包含 DCP 头、不链接 DCP；适配层只使用 `dcp::plugin_api`。
- 可执行程序使用 `dcp::plugin_application`、`PluginProcessMain.h` 和 `RunPluginMain`；
  登记、RPC、准入、信号、受管进程、退出保障由宿主负责。
- `PluginLaunchOptions` 传入实例选择和算法资源策略，`PluginDataDirectory` 提供实例专属数据根。
  作者资源初始化获得有效操作、字节上限和活动执行额度。
- 静态身份解析、JSON 输入、输入快照按需要额外链接对应窄目标。
- 不安装 HostApp、Shutdown、内部上下文端口和实例配置；公共请求不含准入租约或存储载荷。
- 安装包含公开头、编译好的静态库和 CMake 导出，第三方依赖从同份 `conan/dependencies.py` 准备。
  作者目标列在 `DCP_PLUGIN_SDK_AUTHOR_TARGETS`，`dcp::_sdk_*` 为宿主的静态链接闭包。

## 准备与使用

构建 SDK 并安装到干净前缀：

```sh
DCP_OFFLINE=1 ./scripts/build.sh release --sdk-only
cmake --install build/release --prefix /opt/dcp-sdk --component plugin_sdk
```

插件仓库使用 `find_package(DcpPluginSdk 2.0.0 EXACT CONFIG REQUIRED COMPONENTS author_api_v2)`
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
