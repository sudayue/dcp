# Bellhop 插件（DCP）

本目录为 Bellhop 插件的统一根：对外头文件、插件进程源码与 `plugin.yaml` 同处一处；CMake 在仓库根通过 `add_subdirectory(plugins/bellhop)` 构建。

## 目录布局

```
plugins/bellhop/
├── CMakeLists.txt
├── plugin.yaml
├── src/                  # BellhopPluginMain.cpp、BellhopPluginService.*
└── prebuilt/             # 可选：DCP_BELLHOP_USE_PREBUILT=ON 时放置预编译 lib/include（勿提交）
    ├── include/          # bhc_interface.h 等与源码树一致
    └── lib/
        ├── x86_64/
        └── aarch64/
```

算法头文件与 `nlohmann` 等以 `src/algorithm/bellhop-ly-main` 为唯一来源，经 `bellhop_core` 的 `PUBLIC` 头路径提供给插件链接目标。默认从该目录源码编译 `bellhop_core`；若使用预编译库，将 `libbellhop_core.so` 与头文件放入 `prebuilt/` 对应架构子目录，并配置 `-DDCP_BELLHOP_USE_PREBUILT=ON`。

构建产物仍输出到 `build/<mode>/plugins/bellhop/`（`bin/dcp_plugin_bellhop` 与生成的 `plugin.yaml`）。
