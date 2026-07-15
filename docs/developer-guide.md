# DCP 开发者指南

## 构建与测试

```bash
./scripts/build.sh debug
./scripts/run_tests.sh
./scripts/run_tests.sh --suite plugin
```

依赖由 Conan 2 管理，CMake 使用 Ninja。新增或移动测试时同步更新对应 `test/<module>/CMakeLists.txt`，保持 `dcp_<模块>_<名称>_test` 命名。

## 插件开发选择

| 模式 | 宿主 | 契约 | 适用 |
|---|---|---|---|
| ZIP 模型 | dcp_model_manager | DcpModelApiV1 纯 C 函数表 | 跨工具链、预编译算法，推荐 |
| IPlugin | dcp_plugin_host | C 工厂 + C++ 虚接口 | 与 DCP 同工具链构建的源码插件 |

两类插件都由外部监督器启动，主动向 Worker 注册。Worker 不创建插件进程。

## ZIP 模型

目录：

```text
model/
├── model_info.json
└── lib/libmodel.so
```

最小配置：

```json
{
  "name": "ModelName",
  "version": "1.0.0",
  "dynamic_link_lib_name": "libmodel.so",
  "calc_function_name": "DcpGetModelApiV1",
  "calc_func_signature": "dcp_model_api_v1",
  "function": ["calculate"],
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

实现 `src/plugins/sdk/DcpModelApi.h` 定义的函数表。模型分配的结果必须由自己的 `free_result` 释放，所有 C ABI 函数不得抛出异常。详见 [model-abi-v1.md](model-abi-v1.md)。

## IPlugin

`plugin.yaml` 至少包含 plugin id、version、protocol version、library 和 algorithms。实现 `IPlugin` 并使用 `DCP_EXPORT_PLUGIN` 导出工厂。

IPlugin 对象含 C++ 虚表和 STL 类型，只能使用与宿主相同 GCC major、libstdc++ major、C++17、目标架构和 `_GLIBCXX_USE_CXX11_ABI` 构建。默认 `max_concurrency=1`；提高该值前必须证明 Execute 可重入。

## 注册与路由

插件启动时生成新的 instance id。RegistrationSession 完成注册、抖动续租、Worker 重启后的退避重注册和条件注销。注册密钥、advertised endpoint 与 Worker 白名单配置见 [plugin-security.md](plugin-security.md)。

作业请求使用 oneof 路由目标：稳定 plugin id 或 catalog id。Master 同步解析 catalog id；未知/冲突别名在创建作业前拒绝。下游只传 plugin id。

## 测试要求

改动插件框架时至少覆盖适用路径：

- 协议 presence、未知/冲突路由。
- instance/generation/token 的旧操作不能删除新实例。
- 租约过期、Worker/Master 重启收敛、乱序快照。
- Handshake 字段不匹配、HMAC 错误/重放、禁止 endpoint。
- ABI 版本/结构/函数错误、异常、输入/结果/并发限制。
- SQLite schema、损坏 JSON、并发和陈旧行隔离。

每个阶段运行 clang-format、完整 Debug 构建和全量测试。禁止在 `src/` 内直接链接 `src/algorithm`；算法只能通过独立插件进程进入执行链。

## 观测

brpc `/vars` 提供 `dcp_plugin_*` 指标。日志不得记录完整 payload、HMAC、nonce 或 lease token。故障排查以 request id、plugin id、instance id、worker instance id、generation、endpoint、revision 和 error code 为关联键。
