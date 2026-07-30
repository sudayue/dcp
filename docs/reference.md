# DCP 参考手册

本手册合并了开发者指南、插件子系统、依赖与提交规范、用户指南、HTTP 接口、配置参考与部署指南。各章节原为独立文档，内容按主题重新组织；系统整体架构见 [architecture.md](architecture.md)。

## 目录

1. [开发者指南](#开发者指南)
2. [插件子系统](#插件子系统)
   - [动态插件接入与运行协议](#动态插件接入与运行协议)
   - [ZIP 模型纯 C ABI v1](#zip-模型纯-c-abi-v1)
   - [插件注册与控制面部署安全](#插件注册与控制面部署安全)
   - [插件框架故障矩阵](#插件框架故障矩阵)
   - [路由迁移兼容策略](#路由迁移兼容策略)
   - [ModelLoader 安全 dlopen 与崩溃诊断](#modelloader-安全-dlopen-与崩溃诊断)
3. [新增第三方库依赖](#新增第三方库依赖)
4. [提交规范](#提交规范)
5. [用户使用指南](#用户使用指南)
6. [HTTP 接口](#http-接口)
7. [配置参考](#配置参考)
8. [Standalone 部署指南](#standalone-部署指南)

---

## 开发者指南

### 构建与测试

```bash
./scripts/build.sh debug
./scripts/run_tests.sh
./scripts/run_tests.sh --suite plugin
```

依赖由 Conan 2 管理，CMake 使用 Ninja。新增或移动测试时同步更新对应 `test/<module>/CMakeLists.txt`，保持 `dcp_<模块>_<名称>_test` 命名。

### 插件开发选择

| 模式 | 宿主 | 契约 | 适用 |
|---|---|---|---|
| ZIP 模型 | dcp_model_host | DcpModelApiV1 纯 C 函数表 | 跨工具链、预编译算法，推荐 |
| IPlugin | dcp_plugin_host | C 工厂 + C++ 虚接口 | 与 DCP 同工具链构建的源码插件 |

两类插件都由外部监督器启动，主动向 Worker 注册。Worker 不创建插件进程。

### ZIP 模型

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

实现 `src/plugins/sdk/DcpModelApi.h` 定义的函数表。模型分配的结果必须由自己的 `free_result` 释放，所有 C ABI 函数不得抛出异常。详见本文「ZIP 模型纯 C ABI v1」一节。

### IPlugin

`plugin.yaml` 至少包含 name、version、protocol version、library 和 algorithms。`dcp_plugin_host` 使用
name/version 从只读 `plugin.db` 查询启用的正数 `plugin_id`，并生成 `host/{plugin_id}` 正式路由；插件返回的
自定义 route 仅可用于内部诊断，不参与注册和调度。实现 `IPlugin` 并使用 `DCP_EXPORT_PLUGIN` 导出工厂。

IPlugin 对象含 C++ 虚表和 STL 类型，只能使用与宿主相同 GCC major、libstdc++ major、C++17、目标架构和 `_GLIBCXX_USE_CXX11_ABI` 构建。默认 `max_concurrency=1`；提高该值前必须证明 Execute 可重入。

### 注册与路由

插件启动时生成新的 `instance_id`。RegistrationSession 使用 `route_key + instance_id` 完成注册、抖动续租、
Worker 重启后的退避重注册和条件注销。advertised endpoint 与 Worker 白名单配置见
本文「插件注册与控制面部署安全」一节。

新作业请求以 `route_key` 为唯一执行路由，下游只传 `route_key`。

### 测试要求

改动插件框架时至少覆盖适用路径：

- 协议字段、未知/冲突路由。
- 旧 `route_key + instance_id` 操作不能删除替代实例。
- 租约过期、Worker/Master 重启收敛、乱序快照。
- Handshake 字段不匹配和禁止 endpoint。
- ABI 版本/结构/函数错误、异常、输入/结果/并发限制。
- SQLite schema、损坏 JSON、并发和陈旧行隔离。

每个阶段运行 clang-format、完整 Debug 构建和全量测试。禁止在 `src/` 内直接链接 `src/algorithm`；算法只能通过独立插件进程进入执行链。

### 观测

brpc `/vars` 提供 `dcp_plugin_*` 指标。日志不得记录完整 payload。插件故障排查以 `route_key`、`plugin_id`、
`instance_id`、endpoint、revision 和 error code 为关联键。

---

## 插件子系统

### 动态插件接入与运行协议

#### 插件包

ZIP 模型目录包含：

```text
model/
├── model_info.json
└── lib/
    └── libmodel.so
```

`dcp_model_host` 读取模型元数据，并从只读 `plugin.db` 解析统一的正数 `plugin_id`，生成
`model/{plugin_id}` 形式的 `route_key`，加载动态库并监听 PluginRuntimeService。它不会由 Worker 拉起；
部署脚本或进程监督器启动后，通过 `--register_to` 主动注册。

#### 启动

```bash
dcp_model_host \
  --model_dir=/opt/dcp/plugins/model \
  --plugin_db=/opt/dcp/data/plugin.db \
  --rpc=0.0.0.0:9001 \
  --advertise=model-a.plugins.dcp.internal:9001 \
  --register_to=worker-a:8720
```

ModelHost 当前仍使用 gflags 处理模型专用参数；Master、Worker、Standalone 使用唯一 `--config=<path>` 参数。两者不要混淆。

#### 注册字段

RegisterPlugin 上报调度与运行实例字段：`route_key`、`instance_id`、version、RPC endpoint、metadata digest，
并嵌入共享 `PluginDescriptor`。Model 描述符包含唯一算法，Host 描述符包含能力列表；模型展示 JSON 使用外层
`model_info_json` 字段，不能参与身份或路由决策。成功响应只返回租约 TTL。

Worker 先校验 endpoint、正数 plugin_id 与 `model/<plugin_id>` 路由一致性，再反向 Handshake。禁止 endpoint
不会触发反连。注册成功后实时路由立即可用；plugin_runtime.db 写失败只影响诊断数据，不中断执行面或快照。

#### ABI

新动态库使用 `DcpModelApiV1`，配置：

```json
{
  "calc_func_signature": "dcp_model_api_v1",
  "calc_function_name": "DcpGetModelApiV1",
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

完整函数表、内存所有权和旧 ABI 迁移见本文「ZIP 模型纯 C ABI v1」一节。

#### 生命周期

- 正常运行：插件每 TTL/3 加抖动续租。
- Worker 重启：续租失败后插件执行完整重注册，无需重启插件。
- 插件异常退出：Worker 在租约 TTL 内移除路由。
- 正常退出：插件使用当前 `route_key + instance_id` 条件注销。
- Master 重启：Worker 的周期完整快照重建调度目录。

#### 安全与排障

生产环境须配置最小 endpoint 白名单和跨主机 mTLS（DCP 本身不提供应用层认证）。查看 brpc `/vars` 中
`dcp_plugin_*` 指标，并按 `route_key`、`instance_id`、endpoint 关联日志。详见
本文「插件注册与控制面部署安全」一节。

### ZIP 模型纯 C ABI v1

#### 接口

新模型动态库应包含 [DcpModelApi.h](../src/plugins/sdk/DcpModelApi.h)，导出 `DcpGetModelApiV1`，并在 `model_info.json` 中声明：

```json
{
  "calc_func_signature": "dcp_model_api_v1",
  "calc_function_name": "DcpGetModelApiV1",
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

获取器返回静态生命周期的 `DcpModelApiV1` 函数表。宿主加载时验证 `abi_version`、`struct_size` 以及 `execute`、`free_result`、`health_check` 三个必需函数。

`execute` 的输入内存只在调用期间有效。输出由模型分配，成功或失败时均应通过输出参数准确返回地址和长度；宿主使用同一函数表的 `free_result` 释放，避免跨 DSO 混用分配器。所有函数都不得让 C++ 异常越过纯 C ABI。

#### 兼容与弃用

`string_ref` 和 `cstr` 仍保留一个迁移周期，加载时会输出弃用告警：

- `string_ref` 依赖相同编译器、libstdc++ major、`_GLIBCXX_USE_CXX11_ABI` 和 C++17 构建选项，不是稳定 ABI。
- `cstr` 仍假定算法使用与宿主兼容的 `malloc/free`。

新模型不得再使用这两个旧签名。未知 ABI、版本不兼容、结构尺寸不足或缺少必需函数都会在服务启动前拒绝加载。

`IPlugin` 模式虽然使用 C 链接工厂函数，但对象本身仍包含 C++ 虚表、`std::string` 和 `std::vector`。它只支持与宿主使用相同 GCC major、libstdc++ major、C++17、目标架构及 `_GLIBCXX_USE_CXX11_ABI` 值构建的插件，不作为跨工具链 ABI。需要跨工具链发布时应使用本页的纯 C 函数表模式。

#### 并发与资源限制

模型默认 `max_concurrency=1`，框架串行调用第三方算法。只有模型明确可重入时才可提高并发数；等待数达到 `max_queue_depth` 后新请求立即失败。

宿主在进入动态库前检查输入大小，并在复制结果前检查输出大小。PluginHost 对 `IPlugin` 采用相同的默认串行、队列、输入和结果限制。算法异常会转换成插件错误响应，不会越过 RPC 服务边界。

RPC `timeout_ms` 限制调用方等待时间，无法安全中断已经进入第三方本地代码的线程。DCP 将每个插件放在独立进程中；对不可信或可能永久阻塞的算法，部署系统必须配置进程级超时、健康探测和自动重启。不要尝试在线程内强制取消 C/C++ 算法。

#### 迁移步骤

1. 在模型工程中包含 SDK 头并实现 v1 函数表。
2. 保留旧导出符号，同时新增 `DcpGetModelApiV1`。
3. 将测试环境的 `calc_func_signature` 切换到 `dcp_model_api_v1`，验证输入、输出、健康检查和释放路径。
4. 发布新动态库和 `model_info.json`。
5. 确认不再出现旧 ABI 弃用日志后，在下一兼容版本删除旧导出。

### 插件注册与控制面部署安全

#### 安全边界

DCP 不在应用层提供 Master↔Worker、Worker↔Plugin 控制链路的身份认证。部署前提：

- DCP 各进程运行在可信内网或受控主机环境；
- 网络访问控制由防火墙、容器网络或部署平台负责；
- 跨主机链路的传输安全（加密与对端身份）由部署在 DCP 进程前的 mTLS 代理承担。

控制面仍保留两类非认证性质的一致性校验：

- **插件反连地址策略**：限制 Worker 可反向连接的插件 endpoint，避免误连或 SSRF。
- **Handshake 身份绑定**：确认注册声明与插件进程实际服务能力一致。

租约操作以 `route_key + instance_id` 精确匹配当前注册实例。协议不包含 `generation` 或 `lease_token`；这只是
实例一致性校验，不是身份认证。可信边界仍由网络隔离和外部 mTLS 承担。

#### 插件反连地址策略

Worker 在建立反向 Handshake Channel 前校验 `advertised_endpoint`：

- `127.0.0.1`、`localhost`、`::1` 始终允许。
- `allowed_plugin_endpoint_hosts` 可配置精确主机、IPv4 CIDR 或以点开头的 DNS 后缀。
- 端口必须是 1～65535 的十进制整数。
- 禁止地址不会触发 DNS 查询或反向连接。

容器部署示例：

```yaml
worker:
  allowed_plugin_endpoint_hosts:
    - ".plugins.dcp.internal"
    - "10.42.0.0/16"
```

不要配置过宽 CIDR，也不要允许云环境元数据地址。DNS 后缀规则要求主机名在后缀前至少还有一个标签。

#### Handshake 身份绑定

Worker 反连后同时核对协议版本、`route_key`、`instance_id`、插件版本和 `metadata_digest`。任一字段不一致都
拒绝注册，不写 SQLite，也不加入实时路由。这是服务身份与版本一致性确认，不等同于身份认证。

#### TLS/mTLS 部署

DCP 进程不加密业务载荷。跨主机生产部署必须在每个进程前放置支持双向 TLS 的传输代理（例如服务网格 sidecar），DCP 进程只监听回环地址，代理负责：

1. 校验对端工作负载证书和服务身份。
2. 将通过认证的连接转发到 DCP 回环端口。
3. 限制仅开放 Master↔Worker、Worker↔Plugin 所需服务。

证书轮换采用“双信任窗口”：先下发同时信任新旧 CA 的 trust bundle，再轮换叶证书，确认所有实例使用新证书后移除旧 CA。

#### 运维检查

- 为 Worker 配置最小 `allowed_plugin_endpoint_hosts`，不要允许云元数据地址或无边界网段。
- 监控“Handshake 身份不一致”“插件发布地址不在允许范围内”日志计数。
- 跨主机部署确认 mTLS 代理与证书信任链就绪。

### 插件框架故障矩阵

发布前结合 `scripts/check-plugin-framework.sh` 执行自动化门禁。

| 故障场景 | 预期行为 | 回归测试 |
|---|---|---|
| 注册字段或反向 Handshake 身份不一致 | 注册失败，不写入路由表 | `WorkerComponentTest.cpp` |
| 插件通告地址越权 | Handshake 前拒绝注册 | `WorkerComponentTest.cpp` |
| 插件停止主动续租 | 租约到期后驱逐并从 Worker 快照消失 | `PluginRegistryTest.cpp`、`WorkerComponentTest.cpp` |
| 旧健康探测结果晚于实例替换或续租 | 条件比较失败，不驱逐当前实例 | `PluginRegistryTest.cpp`、`WorkerComponentTest.cpp` |
| Worker 重启而插件仍运行 | 续租失败后执行完整重注册 | `RegistrationSessionTest.cpp` |
| Master 收到旧或重复快照 | 旧快照被拒绝，重复快照幂等 | `WorkerDirectoryTest.cpp` |
| Worker 满载或 route_key 不存在 | 分别返回资源耗尽或不存在 | `WorkerRouterTest.cpp`、`JobManagerTest.cpp` |
| Worker 失联或实例替换 | 绑定的未完成 Job 失败，不跨 Worker 重放 | `JobManagerTest.cpp`、`WorkerControlGatewayTest.cpp` |
| 插件执行并发或队列达到上限 | 快速返回资源耗尽，不无限堆积 | `PluginHostServiceTest.cpp`、`ExecutionStoreTest.cpp` |
| 插件模型 ABI 不匹配或抛出异常 | 加载或 ABI 边界处转成稳定错误 | `ModelLoaderTest.cpp` |
| 展示元数据写入失败 | 实时租约和路由继续工作，元数据标记降级 | `PluginMetadataStoreTest.cpp` |

日志记录适用的 `job_id`、`route_key`、`instance_id`、`worker_instance_id`、快照 revision 和错误
分类，不记录完整业务载荷。租约驱逐与快照拒绝持续增长时，应检查进程重启、网络抖动和发布版本是否一致。

### 路由与协议兼容策略

#### 内部 Proto

Master、Worker 与 Plugin Process 由 DCP 统一发布，内部 Proto 不提供跨版本滚动兼容。涉及
`worker_control.proto`、`worker_execution.proto`、`plugin_descriptor.proto`、`plugin_registration.proto` 或
`plugin_runtime.proto` 的变更时，
必须协调升级并重启全部 DCP 进程。删除的字段号仍应按 protobuf 规则保留或 `reserved`，避免后续误复用。

#### 北向 HTTP

新接口以 `route_key` 为唯一执行路由：

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
```

`GET /api/dcp/v1/jobs/status?job_id=...` 作为查询兼容形式继续可用。`POST /api/dcp/v1/jobs/calculate`
兼容旧 `id + input_payload` envelope；`id` 仅在 HTTP 边界解释为 `plugin_id`，解析为 `route_key` 后解包
`input_payload`。旧的
`plugin_id` URL 路由与 `/api/dcp/v1/jobs/submit` 不再提供。

#### 模型 ABI

稳定模型 ABI 入口为 `DcpGetModelApiV1`，返回带 `abi_version` 和 `struct_size` 的 `DcpModelApiV1`。ABI 结构只能
尾部扩展；不兼容语义必须发布新入口和新版本。

### ModelLoader 安全 dlopen 与崩溃诊断

`ModelLoader`（`src/plugins/ModelHost/Loader/ModelLoader.cpp`）在加载预编译算法 `.so` 时内联了多层诊断，解决
**「dlopen 崩溃 -> 无任何日志 -> 无法定位」**的死角问题。该功能原由已删除的 `DylibLoader` 类提供，现直接编入 `ModelLoader`。

#### 问题背景

`dlopen(lib.so, RTLD_NOW)` 在加载时立即解析全部符号并执行 `.init_array` 中的构造函数。
如果 `.so` 编译时启用了当前 CPU 不支持的指令集扩展（如 AVX-512），CPU 会触发 `SIGILL`，
内核直接终止进程。此时 `dlopen` **之后的任何日志代码都不会执行**。

常见触发场景：
- 在新款 CPU 上以 `-march=native` 编译，部署到旧款 CPU（如 Xeon E5 系列无 AVX2）
- WSL2 虚拟化环境下部分 SIMD 指令未被完整暴露
- 交叉编译工具链生成了错误的 `-march` 默认值

#### 三层诊断

```
ModelLoader::Load(libPath)
│
├── ① 前置检查（必执行，无论如何都会输出）
│     CheckLibArchCompatible -> ELF 头（class, machine）+ CPU flags（/proc/cpuinfo）
│     输出到 LOG(INFO)，崩溃前已落盘
│
├── ② 安装临时 SIGILL/SIGSEGV 处理器（仅 Linux）
│     仅 dlopen 调用期间存活，完成后立即恢复
│     崩溃时 write() 库路径 + 故障地址到 stderr
│     恢复默认信号行为，core dump 正常生成
│
├── ③ ::dlopen()
│
├── ④ 恢复原始信号处理器
│
└── ⑤ dlerror() 输出（常规失败场景）
```

##### 诊断输出示例

**正常加载（前置日志）**：

```
INFOLOG [ModelLoader] Loading library: /opt/dcp/plugins/bellhop/lib/libalgo.so
INFOLOG [ModelLoader]   file: exists, size=2456789 bytes, readable=yes
INFOLOG [ModelLoader]   ELF: 64-bit, e_machine=62 (EM_X86_64=62, EM_AARCH64=183)
INFOLOG [ModelLoader]   CPU flags: avx avx2 fma sse4_2 bmi1 bmi2 ...
```

**架构不匹配**：

```
ERRLOG [ModelLoader]   ARCH MISMATCH: host=x86_64, library e_machine=183
```

**SIGILL 崩溃（stderr）**：

```
=== ModelLoader CRASH HANDLER ===
signal=SIGILL(4) pid=12345
loading: /opt/dcp/plugins/bellhop/lib/libalgo.so
fault at RIP=0x7f123456789a
Use: addr2line -fe <lib.so> <offset>  to locate source line
Core dump will follow.
=== end ===
```

#### 诊断函数

##### CheckLibArchCompatible

在 `dlopen` 前调用，读取 ELF 头并与当前 CPU 架构比对：

```cpp
#include "plugins/ModelHost/Loader/ModelLoader.h"

bool ok = dcp::plugin::ModelLoader::CheckLibArchCompatible(libPath);
```

- 读取 ELF header 的 `e_ident[EI_CLASS]`（32/64 位）和 `e_machine`（EM_X86_64=62, EM_AARCH64=183）
- 与当前架构比对，不匹配时输出 `ERRLOG` 并返回 `false`
- 所有诊断日志在 `dlopen` 前落盘，崩溃不影响诊断可见性

##### 诊断结构体字段

`CheckLibArchCompatible` 通过 `ReadElfHeader` 读取的信息：

| 字段 | 类型 | 说明 |
|------|------|------|
| `libPath` | `std::string` | 库路径 |
| `fileSize` | `int64_t` | 文件大小（字节），-1 表示 stat 失败 |
| `fileExists` | `bool` | 文件是否存在 |
| `fileReadable` | `bool` | 文件是否可读 |
| `elfClass` | `int` | ELF class：1=32位, 2=64位 |
| `elfMachine` | `int` | e_machine：62=EM_X86_64, 183=EM_AARCH64 |
| `cpuFlags` | `std::string` | 当前 CPU 指令集标志（空格分隔） |

#### 调用方

`ModelLoader::Load()` 内部直接完成 dlopen，调用方只需指定算法 `.so` 路径：

```cpp
// src/plugins/ModelHost/Loader/ModelLoader.cpp
void* handle = ::dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
```

dlopen 前后插入 `CheckLibArchCompatible` 前置诊断 + 临时 SIGILL/SIGSEGV 处理器，
崩溃诊断自动生效，无需额外适配。

#### 设计要点

| 决策 | 原因 |
|------|------|
| 信号处理器在 dlopen 前安装、后立即恢复 | 生命周期 <100ms，不影响其他代码路径 |
| 信号处理器使用 `snprintf` + `write()` | `snprintf`（`%d`/`%s`/`%lx`）在 glibc 上是实战安全的；`write()` 是 POSIX async-signal-safe |
| `SA_RESETHAND` | 即使处理器自身出错，下次信号直接走默认行为，不会死循环 |
| 信号处理器中恢复默认后 `raise()` | 保证 core dump 正常生成，运维侧不受影响 |
| CPU flags 用静态变量缓存 | 多个插件连续 dlopen 时只读一次 `/proc/cpuinfo` |
| `#ifdef __linux__` 隔离信号处理器 | macOS/Windows 仅有前置诊断，无信号处理器 |
| 无需 CMake option | 信号处理器只在 dlopen 瞬间存活，零性能影响，无兼容性风险 |

#### 故障排查流程

```
dlopen 失败
│
├─ 有 ERRLOG "dlopen failed: ..."
│   -> 常规失败（符号缺失、依赖库缺失等），看 dlerror() 即可
│
├─ 有前置日志 "Loading library" 但之后直接 SIGILL
│   -> stderr 上有 CRASH HANDLER 输出，用 RIP + addr2line 定位问题指令
│
└─ 无任何日志
    -> 崩溃发生在 ModelLoader 代码之前（不太可能）
    -> 检查 core dump：gdb <binary> <core> -> bt
```

**从 RIP 定位源码行**：

```bash
# 从 stderr 上获取 RIP 值，减去 .so 加载基址（可用 pmap <pid> 查看）
offset=$((RIP - BASE_ADDR))
addr2line -fe /path/to/lib.so $offset
```

---

## 新增第三方库依赖

本文说明在 DCP 中**新增**第三方库依赖时的推荐流程。DCP 依赖管理统一由 Conan 2 负责。

### 1. 原则

1. **优先 ConanCenter**：能用 ConanCenter 现成 recipe 的，直接在 `conanfile.py` 的 `requires` 中声明版本。
2. **自建 recipe**：ConanCenter 没有或不满足要求时，在 `conan/recipes/<name>/all/` 下编写自建 recipe（参考 `conan/recipes/brpc/`）。
3. **版本固定**：在 `conanfile.py` 中固定版本号，避免 `latest` 等浮动引用。
4. **架构支持**：Conan profile（`conan/profiles/amd64`、`conan/profiles/aarch64`）控制目标架构，依赖需支持双架构编译。

### 2. 接入步骤

#### 2.1 声明依赖

在 [`conanfile.py`](../conanfile.py) 的 `requires` 中添加：

```python
requires = (
    "brpc/1.17.0",
    "protobuf/3.21.12",
    ...
    "<name>/<version>",   # 新增依赖
)
```

如需调整选项（如 `shared`、`nothreads` 等），在 `default_options` 中以 `"<name>/*:<option>": <value>"` 形式声明。

#### 2.2 CMake 解析

[`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) 通过 Conan 的 `CMakeDeps` 生成器调用 `find_package(CONFIG)` 解析依赖。新增依赖需在此处添加：

```cmake
find_package(<name> CONFIG REQUIRED)
```

如该依赖需供多个模块以统一别名引用，添加 `dcp::` 别名（CMake ≥3.11 可别名 IMPORTED target）：

```cmake
add_library(dcp::<alias_name> ALIAS <name>::<target>)
```

Conan 导入目标会传播自己的头文件路径；不要再创建聚合所有第三方头路径的 INTERFACE 目标。
由直接使用该依赖的最窄业务目标声明链接关系，并按公开接口是否暴露该依赖选择 `PRIVATE` 或 `PUBLIC`：

```cmake
target_link_libraries(<owning_target> PRIVATE dcp::<alias_name>)
# owning_target 的公开头包含该依赖头时改用 PUBLIC
```

#### 2.3 使用依赖

在具体 `CMakeLists.txt` 里执行：

```cmake
target_link_libraries(<target> PRIVATE|PUBLIC dcp::<alias_name>)
# 或直接用 Conan 生成的目标名
target_link_libraries(<target> PRIVATE <name>::<target>)
```

#### 2.4 自建 recipe（仅 ConanCenter 不满足时）

参考 `conan/recipes/brpc/all/`：包含 `conanfile.py`（recipe）与 `conandata.yml`（源码 URL/sha256）。在 `conan/recipes/<name>/config.yml` 中声明可用版本。构建前需 `conan export conan/recipes/<name>/all --version=<version>` 注册到本地 cache（`scripts/build.sh` 的 Conan 流程会自动处理 brpc，新增 recipe 需在 `scripts/build.sh` 与 `docker/Dockerfile.build-base` 中补一行 `conan export`）。

### 3. 离线 / Docker 构建

- **本地离线**：`scripts/build/prepare_source_cache.sh` 打包全量 Conan cache，目标机 `scripts/build.sh --cache-restore <file>` 恢复后构建。
- **Docker**：`docker/Dockerfile.build-base` 固化 Conan 依赖编译层（首次联网构建一次），`docker/Dockerfile.standalone` 从该镜像出发仅编译 DCP 源码。新增依赖只需重建 build-base 镜像。

### 4. 参考文件

| 文件 | 作用 |
|------|------|
| [`conanfile.py`](../conanfile.py) | Conan 2 依赖声明（requires / options） |
| [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) | `find_package(CONFIG)` 解析依赖、`dcp::` 别名、RPATH |
| [`conan/recipes/brpc/all/`](../conan/recipes/brpc/all/) | 自建 Conan recipe 示例 |
| [`conan/profiles/amd64`](../conan/profiles/amd64) / [`conan/profiles/aarch64`](../conan/profiles/aarch64) | Conan 架构 profile |

---

## 提交规范

### 1. 提交信息格式

```
<类型>(<范围>): <简短描述>

[可选的详细说明]
```

范围（scope）可选，如 `master`、`worker`、`common`、`plugin` 等。

### 2. 类型前缀

| 前缀 | 说明 |
|------|------|
| feat | 新功能 |
| fix | 缺陷修复 |
| refactor | 代码重构（不改变功能） |
| docs | 文档更新 |
| style | 代码格式调整（不影响功能） |
| test | 测试相关 |
| chore | 构建/工具/辅助任务 |
| perf | 性能优化 |
| ci | CI/CD 相关 |

### 3. 规则

1. **语言**：提交信息使用中文描述
2. **简短描述**：不超过 50 个字符
3. **详细说明**：超过一行时，与简短描述之间留空行
4. **类型小写**：类型前缀统一使用小写
5. **冒号后空格**：类型与描述之间有空格
6. **禁止 AI 工具署名**：提交信息中不得包含 AI 工具（如 Qoder、Cursor 等）的署名或推广链接

### 4. 示例

```
feat(docker): 添加 Docker 容器化部署支持

- 添加 Dockerfile 和 docker-compose.yml
- 添加容器启动/停止脚本
- 支持 Master 和 Worker 分离部署
```

```
fix(worker): 修复 worker 启动时 master 未就绪的问题

添加启动脚本中的 master 就绪等待逻辑
```

```
refactor(scripts): 重构 package.sh 使用函数封装

- 提取 copy_binaries、copy_configs 等函数
- 从 heredoc 内联生成改为读取源文件
```

---

## 用户使用指南

### 1. 系统组成

| 进程 | 说明 |
|------|------|
| `dcp_master` | HTTP API 服务，管理作业状态，分发作业到 Worker |
| `dcp_worker` | 管理本地插件进程，将算法请求转发给插件，向 Master 返回结果 |
| `dcp_standalone` | 单机模式，Master + 本地执行一体化，无 RPC 开销 |
| 插件进程 | Bellhop 等算法插件，通过 brpc 暴露 Handshake / Execute / HealthCheck |

### 2. 构建

```bash
./scripts/build.sh debug     # Debug 构建
./scripts/build.sh release   # Release 构建
./scripts/build.sh clean     # 清理
```

### 3. 配置

所有进程共用 `config/dcp.yaml`（YAML 格式）。详见本文「配置参考」一节。

唯一 CLI 参数为 `--config=<path>`（默认 `config/dcp.yaml`）。

### 4. 运行

#### 启动 Master

```bash
./build/debug/src/master/dcp_master
```

#### 启动 Worker

```bash
./build/debug/src/worker/dcp_worker
```

Worker 根据 `dcp.yaml` 中的 `worker.master_control_address` 和 `worker.endpoint` 配置连接 Master 并注册。

#### 启动 Standalone（单机）

```bash
./build/debug/src/standalone/dcp_standalone
```

#### 插件包布局

Worker 不扫描或拉起插件进程；插件由 systemd、Kubernetes 或部署脚本启动后主动向 Worker 注册。PluginHost 源码插件包布局为：

```text
build/debug/plugins/
└── bellhop/
    ├── plugin.yaml
    └── bin/
        └── dcp_plugin_bellhop
```

源码 Host 启动时必须额外传入 `--plugin_db=/opt/dcp/data/plugin.db`。清单中的 name/version 必须在
`plugin_info` 中存在启用的 `type='host'` 记录；否则进程在监听和注册前快速失败。

### 5. API 参考

#### 端点总览

| 方法 | 路径 | 说明 |
|------|------|------|
| `POST` | `/api/dcp/v1/plugins/{route_key}/jobs` | 提交异步作业 |
| `POST` | `/api/dcp/v1/plugins/{route_key}/calculate` | 提交同步计算作业 |
| `POST` | `/api/dcp/v1/jobs/calculate` | 兼容 `id + input_payload` 的旧同步计算调用 |
| `GET` | `/api/dcp/v1/jobs/{job_id}` | 查询作业状态 |
| `GET` | `/api/dcp/v1/jobs/status?job_id=...` | 兼容 query string 的查询入口 |
| `GET` | `/api/dcp/v1/algorithms` | 查询可用算法列表 |
| `GET` | `/api/dcp/v1/models` | 查询 ZIP 插件模型元数据 |

完整端点与字段定义见本文「HTTP 接口」一节。

> **关于 HTTP Method**：brpc 的 RESTful URL 映射本身不声明 Method，`MasterHttpGateway` 会按上表校验。
> Method 不匹配时返回 HTTP 405。

### 6. 测试

```bash
./scripts/run_tests.sh                        # 全量测试
./scripts/run_tests.sh --suite master         # Master 模块测试
./scripts/run_tests.sh --suite worker         # Worker 模块测试
./scripts/run_tests.sh --suite standalone     # 单机模式测试
./scripts/run_tests.sh --suite http-e2e       # HTTP 端到端测试
./scripts/run_tests.sh --suite unit           # 所有单元测试
./scripts/run_tests.sh --regex '^dcp_master_' # 正则匹配
```

### 7. 打包

```bash
./scripts/build/package.sh distributed debug
# 输出：build/dist/dcp-<version>-debug-<arch>.tar.gz
```

### 8. 安装与部署

```bash
# 安装
./scripts/deploy/install.sh --package ./build/dist/dcp-<version>-<arch>.tar.gz --prefix /opt

# 启动
/opt/dcp/bin/start.sh       # 本机 Master + Worker
/opt/dcp/bin/start.sh m     # 仅 Master
/opt/dcp/bin/start.sh w     # 仅 Worker
/opt/dcp/bin/start.sh s     # Standalone

# 停止
/opt/dcp/bin/stop.sh

# 卸载
./scripts/deploy/uninstall.sh --prefix /opt
```

### 9. 排障

#### Worker 启动失败

- 检查 `dcp.yaml` 中 `worker.master_control_address` 是否正确
- 检查 `plugin_dir` 下是否有 `plugin.yaml`
- 检查插件可执行文件是否存在

#### Master 看不到算法

- Worker 是否已成功注册（观察 Master 日志）
- 插件 Handshake 是否成功（观察 Worker 日志）
- `GET /api/dcp/v1/algorithms` 是否返回期望的算法名

#### 插件执行失败

- 查看 Worker 日志中的插件调用错误
- 确认插件进程是否被拉起
- 检查输入 JSON 格式是否有效

### 10. 当前约束

- 插件协议版本：`kPluginProtocolVersion = 3`
- 作业路由统一通过 `route_key` 指定目标模型，不再使用 `plugin_id` 或 `algorithm` 字段

---

## HTTP 接口

### 概述

DCP 通过 **brpc RESTful mapping** 将 HTTP 请求路由到对应的 Protobuf RPC 方法。Master 禁用 brpc 自动 body
转换，由 `MasterHttpGateway` 显式解析请求，并按 Protobuf JSON 映射序列化响应。

| 项目 | 说明 |
|------|------|
| **Master 服务端口** | 默认 `8710`（可在 `config/dcp.yaml` 中配置 `port`） |
| **协议** | HTTP/1.1，请求/响应体均为 JSON |
| **路径前缀** | `/api/dcp/v1/` |
| **HTTP Method** | `MasterHttpGateway` 校验每个入口的 GET/POST 语义 |
| **序列化** | Gateway 显式解析请求并按 Protobuf JSON 映射输出响应 |

#### 响应 code -> HTTP Status Code 映射

| `code` | HTTP Status | 含义 |
|--------|-------------|------|
| 0 | 200 OK | 成功 |
| 1001 | 400 Bad Request | 请求参数无效 |
| 1002 | 404 Not Found | 资源不存在 |
| 1003 | 409 Conflict | 资源冲突 |
| 2002 | 503 Service Unavailable | 服务不可用 |
| 2003 | 504 Gateway Timeout | 计算超时 |
| 2001 或其他 | 500 Internal Server Error | 内部错误 |

Method 不匹配时返回 HTTP 405 和结构化 JSON 错误响应。

### API 端点

#### 1. 提交作业（异步）

```
POST /api/dcp/v1/plugins/{route_key}/jobs
```

提交异步作业，立即返回 `job_id`，客户端后续通过 [`/jobs/{job_id}`](#3-查询作业状态) 轮询结果。

`route_key` 从 URL 获取。请求体直接是插件 JSON object，允许空对象 `{}`。Master 和 Worker 将原始 JSON
文本透传给 Plugin，不解析其中的业务字段。

**请求示例：**

```json
{
    "data": "hello"
}
```

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `job_id` | string | 作业唯一 ID |
| `status` | string | `PENDING` / `FAILED` |

**成功响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "job_id": "uuid-string",
    "status": "PENDING"
}
```

**拒绝响应示例：**

```json
{
    "code": 1002,
    "message": "route_key 没有可用 Worker",
    "job_id": "uuid-string",
    "status": "FAILED"
}
```

#### 2. 同步计算（阻塞）

```
POST /api/dcp/v1/plugins/{route_key}/calculate
```

直接执行同步计算并返回结果，不创建 Job。Worker RPC 超时由 `master.channel.timeout_ms` 控制。

**请求体（JSON）：**

与异步接口相同：请求体直接是插件 JSON object。

旧客户端可继续使用以下兼容形式：

```http
POST /api/dcp/v1/jobs/calculate
Content-Type: application/json

{
    "id": 7,
    "input_payload": {
        "freq": [100, 200]
    }
}
```

其中 `id` 是 `plugin_id` 的旧 HTTP 参数名，必须是正整数。Master 通过当前有效模型目录将其解析为
`route_key`，并只把 `input_payload` object 作为插件载荷；模型当前不可用时返回 HTTP 404。该兼容只适用于同步入口。

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `status` | string | `SUCCESS` / `FAILED` |
| `result` | object | 插件定义的算法结果，仅 `status=SUCCESS` 时返回 |

**成功响应示例（假设算法返回 `{"output": "hello"}`）：**

```json
{
    "code": 0,
    "message": "ok",
    "status": "SUCCESS",
    "result": {
        "output": "hello"
    }
}
```

**超时响应示例：**

```json
{
    "code": 2003,
    "message": "calculate timeout",
    "status": "FAILED"
}
```

#### 3. 查询作业状态

```
GET /api/dcp/v1/jobs/{job_id}
```

通过 `job_id` 查询作业的执行状态和结果。

**请求参数：**

| 参数 | 位置 | 类型 | 必填 | 说明 |
|------|------|------|------|------|
| `job_id` | URL path | string | 是 | 由异步提交接口返回的作业 ID |

> 兼容入口 `GET /api/dcp/v1/jobs/status?job_id=<job_id>` 仍可用。HTTP GET 不需要请求体。

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `found` | bool | 是否找到该作业 |
| `job_id` | string | 作业 ID |
| `status` | string | `PENDING` / `RUNNING` / `SUCCESS` / `FAILED` / `UNKNOWN` |
| `progress` | double | 执行进度（0.0 ~ 1.0） |
| `result` | object | 算法结果，仅完成后返回 |

**成功响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "found": true,
    "job_id": "uuid-string",
    "status": "SUCCESS",
    "progress": 1.0,
    "result": {
        "output": "hello"
    }
}
```

> 插件负责保证结果是 JSON object；Worker 与 Master 不解释其中字段，只做 protobuf `Struct` 透传。

**作业不存在：**

```json
{
    "code": 1002,
    "message": "Job 不存在"
}
```

#### 4. 查询可用算法

```
GET /api/dcp/v1/algorithms
```

列出当前集群中所有可用的算法名称及其可调度的 Worker 数量。

**请求体：** 无

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `algorithms` | array | 算法列表 |
| `algorithms[].name` | string | 算法名称 |
| `algorithms[].worker_count` | int32 | 支持该算法的 Worker 数量 |

**响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "algorithms": [
        {
            "name": "algorithm_a",
            "worker_count": 3
        },
        {
            "name": "algorithm_b",
            "worker_count": 1
        }
    ]
}
```

#### 5. 查询模型元数据

```
GET /api/dcp/v1/models
```

列出所有 ZIP 插件的 `model_info.json` 元数据。与 [`/algorithms`](#4-查询可用算法) 职责独立：

| 接口 | 用途 |
|------|------|
| `/algorithms` | 返回算法名 + Worker 数量，面向**作业调度** |
| `/models` | 返回完整 `model_info.json` 内容，面向**管理/展示** |

**请求体：** 无

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `models` | array | 模型列表 |
| `models[].route_key` | string | 模型的唯一执行路由 |
| `models[].plugin_id` | int64 | `plugin.db` 分配的持久身份，必须为正数 |
| `models[].model_info` | string | model_info.json 原文 JSON |

**响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "models": [
        {
            "route_key": "model/5",
            "plugin_id": 5,
            "model_info": "{\"version\":\"1.0\",\"functions\":[\"run\"],\"name\":\"my-model\"}"
        }
    ]
}
```

#### 6. 健康检查

```
GET /health
```

brpc 框架内置的健康检查端点。Master 启动时用于探测已注册 Worker 的存活状态。

**请求体：** 无

**响应：** HTTP 200 OK（无响应体）

### 客户端调用示例

```bash
# 提交异步作业
curl -X POST http://localhost:8710/api/dcp/v1/plugins/model/0/jobs \
  -H "Content-Type: application/json" \
  -d '{"data":"hello"}'

# 同步计算
curl -X POST http://localhost:8710/api/dcp/v1/plugins/model/0/calculate \
  -H "Content-Type: application/json" \
  -d '{"data":"hello"}'

# 查询作业状态
curl "http://localhost:8710/api/dcp/v1/jobs/xxx"

# 查询可用算法
curl http://localhost:8710/api/dcp/v1/algorithms

# 查询模型元数据
curl http://localhost:8710/api/dcp/v1/models

# 健康检查
curl http://localhost:8710/health
```

### 补充说明

#### brpc 内置端点

brpc Server 默认开启以下内置端点（`/status`、`/vars`、`/flags` 等），提供进程运行时信息。可按需通过 `ServerOptions` 配置启用或禁用。

#### 南向 RPC 接口（非 HTTP）

以下接口定义在独立的 `MasterWorkerControlService` proto 中，并监听 Worker 控制端口（默认 8711），
仅通过 **baidu_std RPC** 协议（非 HTTP）访问：

| RPC 方法 | 用途 | 请求 | 响应 |
|----------|------|------|------|
| `RegisterWorker` | Worker 向 Master 注册 | `{endpoint, worker_instance_id, ...}` | `{code, message, detected_endpoint, master_epoch}` |
| `UnregisterWorker` | Worker 向 Master 注销 | `{endpoint, worker_instance_id, ...}` | `{code, message}` |
| `ReportWorkerSnapshot` | Worker 上报插件目录快照 | `{endpoint, worker_instance_id, revision, plugins[], ...}` | `{code, message, master_epoch, accepted_revision}` |

#### 插件注册协议（Worker 与 Standalone）

Worker 和 Standalone 均注册 `PluginRegistryService`，定义于
`src/common/Protocol/WorkerPlugin/plugin_registration.proto`：

| RPC 方法 | 用途 |
|----------|------|
| `RegisterPlugin` | 插件携带 route_key、instance_id 和 endpoint 主动注册 |
| `RenewLease` | 插件使用 route_key + instance_id 主动续租 |
| `UnregisterPlugin` | 插件使用 route_key + instance_id 条件注销 |

这些是 baidu_std RPC 接口，非 HTTP。

#### 相关文件

| 文件 | 说明 |
|------|------|
| `src/master/Proto/MasterHttp.proto` | MasterHttpService 北向接口与消息定义 |
| `src/common/Protocol/MasterWorker/worker_control.proto` | MasterWorkerControlService 南向控制接口定义 |
| `src/common/Protocol/MasterWorker/worker_execution.proto` | Master -> Worker 同步和异步执行协议 |
| `src/common/Protocol/WorkerPlugin/plugin_runtime.proto` | Worker ↔ Plugin Process 协议 |
| `src/common/Protocol/WorkerPlugin/plugin_registration.proto` | 插件容器注册协议（Standalone） |
| `src/master/Gateway/MasterHttpGateway.cpp` | 北向服务实现，含 RESTful URL 映射 |

---

## 配置参考

DCP 使用 **YAML 配置文件**，不再依赖 gflags 命令行参数。唯一的 CLI 参数是 `--config=<path>` 指定配置文件位置（默认 `config/dcp.yaml`）。

### 配置文件结构

所有进程（Master / Worker / Standalone）共用同一个 `config/dcp.yaml`，各进程按需读取自己对应的配置段。

```yaml
# DCP 统一配置文件
# Master / Worker / Standalone 三种进程模式共用此文件。

master:
  port: 8710
  worker_control_port: 8711
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
  worker_directory:
    snapshot_ttl_ms: 45000
    first_snapshot_grace_period_ms: 45000
  job_registry:
    terminal_retention_ms: 3600000
    max_terminal_jobs: 10000
    max_result_bytes_per_job: 8388608
    max_total_result_bytes: 268435456
    cleanup_batch_size: 256

worker:
  master_control_address: "127.0.0.1:8711"
  endpoint: "127.0.0.1:8720"
  max_concurrency: 4
  plugin_lease_ttl_ms: 30000
  health_probe_interval_ms: 30000
  control_plane:
    connect_timeout_ms: 1000
    rpc_timeout_ms: 3000
    max_retry: 3
    health_check_timeout_ms: 500
  plugin_rpc:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 0
  handshake:
    max_attempts: 10
    attempt_timeout_ms: 2000
    total_budget_ms: 20000
    retry_delay_ms: 50
  task_monitor:
    poll_interval_ms: 200
    max_concurrency: 4
    max_queries_per_cycle: 256
    query_failure_threshold: 2
  health_probe:
    rpc_timeout_ms: 1000
    max_concurrency: 4
  snapshot_reporter:
    debounce_ms: 200
    heartbeat_interval_ms: 10000
    initial_backoff_ms: 1000
    max_backoff_ms: 30000
  job_event_dispatcher:
    max_pending_jobs: 1024
    retry_delay_ms: 200
    rpc_timeout_ms: 500
    stop_flush_budget_ms: 500

standalone:
  port: 8710
  plugin_runtime_database_path: "data/plugin_runtime.db"
  allowed_plugin_endpoint_hosts: []

plugin:
  worker_endpoint: "127.0.0.1:8710"

logging:
  level: "INFO"
  dir: "./logs"
```

### 配置段详解

#### Master（master）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `port` | int | 8710 | HTTP 服务监听端口 |
| `worker_control_port` | int | 8711 | Worker 控制 RPC 监听端口 |
| `channel.connect_timeout_ms` | int | 3000 | brpc Channel 连接超时（毫秒） |
| `channel.timeout_ms` | int | 120000 | RPC 调用超时（毫秒） |
| `channel.max_retry` | int | 3 | RPC 失败最大重试次数 |
| `worker_directory.snapshot_ttl_ms` | int | 45000 | 已接受快照的 Worker Session 过期时间（毫秒） |
| `worker_directory.first_snapshot_grace_period_ms` | int | 45000 | 新登记 Worker 首次快照宽限期（毫秒） |
| `job_registry.terminal_retention_ms` | int | 3600000 | 终态 Job 最长保留时间（毫秒） |
| `job_registry.max_terminal_jobs` | int | 10000 | 最多保留的终态 Job 数量 |
| `job_registry.max_result_bytes_per_job` | int | 8388608 | 单个 Job 结果最大存储字节数 |
| `job_registry.max_total_result_bytes` | int | 268435456 | 全部 Job 结果的总存储字节预算 |
| `job_registry.cleanup_batch_size` | int | 256 | 每个维护周期最多清理的终态 Job 数量 |

#### Worker（worker）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `master_control_address` | string | `127.0.0.1:8711` | Master Worker 控制地址（ip:port） |
| `endpoint` | string | `127.0.0.1:8720` | Worker 自身监听地址 |
| `max_concurrency` | int | 4 | 最大并发执行数 |
| `plugin_runtime_database_path` | string | `data/plugin_runtime.db` | 仅用于诊断的插件运行信息数据库 |
| `allowed_plugin_endpoint_hosts` | string[] | `[]` | 允许插件反连的主机或 DNS 后缀 |
| `plugin_lease_ttl_ms` | int | 30000 | Plugin 租约 TTL（毫秒） |
| `health_probe_interval_ms` | int | 30000 | 健康探测轮次间隔（毫秒） |
| `control_plane.connect_timeout_ms` | int | 1000 | 连接 Master 的超时（毫秒） |
| `control_plane.rpc_timeout_ms` | int | 3000 | Master 控制 RPC deadline（毫秒） |
| `control_plane.max_retry` | int | 3 | Master Channel 最大重试次数，必须非负 |
| `control_plane.health_check_timeout_ms` | int | 500 | Master Channel 健康检查超时（毫秒） |
| `plugin_rpc.connect_timeout_ms` | int | 3000 | 反向 Plugin Channel 连接超时（毫秒） |
| `plugin_rpc.timeout_ms` | int | 120000 | Plugin 执行 RPC deadline（毫秒） |
| `plugin_rpc.max_retry` | int | 0 | Plugin 执行 RPC 最大重试次数，默认禁用以避免重复执行 |
| `handshake.max_attempts` | int | 10 | 注册前反向 Handshake 最大尝试次数 |
| `handshake.attempt_timeout_ms` | int | 2000 | 单次 Handshake deadline（毫秒） |
| `handshake.total_budget_ms` | int | 20000 | 一次注册的 Handshake 总预算（毫秒） |
| `handshake.retry_delay_ms` | int | 50 | Handshake 可中断重试间隔（毫秒） |
| `task_monitor.poll_interval_ms` | int | 200 | Execution 状态轮询间隔（毫秒） |
| `task_monitor.max_concurrency` | int | 4 | 状态查询固定并发窗口 |
| `task_monitor.max_queries_per_cycle` | int | 256 | 每轮最多查询任务数 |
| `task_monitor.query_failure_threshold` | int | 2 | 连续查询失败驱逐阈值 |
| `health_probe.rpc_timeout_ms` | int | 1000 | 单次健康探测 deadline（毫秒） |
| `health_probe.max_concurrency` | int | 4 | 健康探测固定并发窗口 |
| `snapshot_reporter.debounce_ms` | int | 200 | 快照变化防抖时间（毫秒） |
| `snapshot_reporter.heartbeat_interval_ms` | int | 10000 | 无变化快照心跳间隔（毫秒） |
| `snapshot_reporter.initial_backoff_ms` | int | 1000 | 快照失败初始退避（毫秒） |
| `snapshot_reporter.max_backoff_ms` | int | 30000 | 快照失败最大退避（毫秒） |
| `job_event_dispatcher.max_pending_jobs` | int | 1024 | 待投递 Job 数上限，必须大于零 |
| `job_event_dispatcher.retry_delay_ms` | int | 200 | JobEvent 失败重试间隔（毫秒） |
| `job_event_dispatcher.rpc_timeout_ms` | int | 500 | 单次 JobEvent RPC deadline，不得大于停机刷新预算 |
| `job_event_dispatcher.stop_flush_budget_ms` | int | 500 | 停机刷新事件的总预算（毫秒） |

#### Standalone（standalone）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `port` | int | 8710 | HTTP 服务监听端口 |
| `plugin_runtime_database_path` | string | `data/plugin_runtime.db` | 仅用于诊断的插件运行信息数据库 |
| `allowed_plugin_endpoint_hosts` | string[] | `[]` | 允许插件反连的主机或 DNS 后缀 |

#### PluginHost（plugin）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `worker_endpoint` | string | `127.0.0.1:8710` | PluginHost 主动注册和续租的 Worker RPC 地址 |

#### 日志（logging）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `level` | string | `INFO` | 日志级别：DEBUG / INFO / WARNING / ERROR |
| `dir` | string | `./logs` | 日志输出目录 |

### 插件进程路径

PluginHost 可执行文件、模型宿主和插件包路径由部署脚本或 CLI 参数传入，不属于 YAML 配置字段。

### 启动方式

```bash
# 使用默认配置
./build/debug/src/master/dcp_master

# 指定配置文件
./build/debug/src/master/dcp_master --config=/path/to/dcp.yaml
```

---

## Standalone 部署指南

本文档涵盖 DCP Standalone 单机模式从**源码编译**到**生产部署**的完整流程。

### 目录

- [1. 前置条件](#1-前置条件)
- [2. 源码编译](#2-源码编译)
- [3. 打包](#3-打包)
- [4. 传输到目标机器](#4-传输到目标机器)
- [5. 安装](#5-安装)
- [6. 配置调整](#6-配置调整)
- [7. 运行](#7-运行)
- [8. systemd 服务化（生产推荐）](#8-systemd-服务化生产推荐)
- [9. 健康验证](#9-健康验证)
- [10. 升级](#10-升级)
- [11. 卸载](#11-卸载)
- [12. 排障](#12-排障)

---

### 1. 前置条件

#### 编译机（开发环境）

| 依赖 | 最低版本 | 说明 |
|---|---|---|
| Ubuntu / Debian | 20.04+ | 其他 Linux 发行版需对应调整 |
| g++ | 9+ | C++17 支持 |
| cmake | 3.16+ | 构建系统 |
| make | 任意 | 构建工具 |
| unzip | 任意 | 插件解压（目标机器也需要） |

```bash
# 编译机安装依赖
sudo apt-get install -y build-essential cmake
```

#### 目标机器（部署环境）

| 依赖 | 说明 |
|---|---|
| Linux (x86_64 / aarch64) | 与编译架构一致 |
| systemd | 进程守护（可选，推荐） |
| unzip | 插件 ZIP 解压 |

```bash
# 目标机器安装运行时依赖
sudo apt-get install -y unzip
```

---

### 2. 源码编译

项目使用 Conan 2 管理依赖，并由统一脚本生成 Ninja 构建。

```bash
cd /path/to/dcp

# Debug 构建
./scripts/build.sh debug

# Release 构建
./scripts/build.sh release

# 完整测试
./scripts/run_tests.sh
```

#### 编译产物

```
build/release/
├── bin/
│   └── dcp_plugin_host          # 插件宿主进程
├── src/
│   ├── master/dcp_master           # Master 进程
│   ├── worker/dcp_worker           # Worker 进程
│   ├── standalone/dcp_standalone   # Standalone 进程
│   └── plugins/ModelHost/dcp_model_host  # ZIP 算法包宿主
└── plugins/
    └── <plugin-name>/           # 各插件产物
        ├── plugin.yaml
        └── lib/*.so
```

#### 编译选项

| 参数 | 说明 |
|---|---|
| `release` / `debug` | 构建类型，默认 `release` |
| `--skip-deps` | 跳过第三方库编译（仅当 `third_party/build/<arch>/` 已存在时可用） |
| `-j<N>` | 并行编译数，默认 `$(nproc)` |

---

### 3. 打包

将构建产物、插件、共享库依赖、配置、启停脚本、systemd 服务文件打包为自包含的 tar.gz 发布包。

```bash
# Standalone 单机模式打包
./scripts/build/package.sh standalone release

# 产物路径
ls build/dist/dcp-standalone-*.tar.gz
# 示例：build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz
```

#### 打包产物结构

```
dcp-standalone-1.0.0-release-x86_64/
├── bin/
│   ├── dcp_standalone           # Standalone 主程序
│   ├── dcp-plugins              # 插件批量管理脚本
│   ├── start.sh                 # 启动脚本（systemd 环境兜底）
│   ├── stop.sh                  # 停止脚本
├── lib/
│   ├── libbrpc.so               # brpc RPC 框架
│   ├── libprotobuf.so.32        # Protobuf 序列化
│   ├── libgflags.so.2.2         # 命令行参数解析
│   ├── libcrypto.so.3           # OpenSSL 加密
│   ├── libssl.so.3              # OpenSSL SSL/TLS
│   ├── libleveldb.so.1          # LevelDB 键值存储
│   ├── libyaml-cpp.so.0.8       # YAML 配置解析
│   └── libz.so.1                # zlib 压缩
├── systemd/
│   └── dcp.service              # 按安装模式生成的 systemd unit
├── conf/
│   └── dcp.yaml                 # 主配置文件
├── data/
│   └── plugin.db                # Model 插件权威身份数据库
├── plugins/models/
│   ├── bin/
│   │   ├── dcp_model_host       # 单模型宿主
│   │   └── dcp-model-ctl        # 模型进程管理脚本
│   ├── installed/               # 已安装模型包
│   ├── logs/
│   └── run/
├── docs/                        # 参考文档
├── install.sh                   # 安装脚本
└── uninstall.sh                 # 卸载脚本
```

> **注意**：共享库依赖通过 `ldd` 自动解析收集，确保目标机器无需安装第三方运行时库。

---

### 4. 传输到目标机器

```bash
# 方式 1：scp
scp build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz user@target-host:/tmp/

# 方式 2：rsync（支持断点续传）
rsync -avP build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz user@target-host:/tmp/

# 方式 3：U 盘 / 共享存储
cp build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz /mnt/usb/
```

---

### 5. 安装

#### 5.1 解包

```bash
cd /tmp
tar -xzf dcp-standalone-1.0.0-release-x86_64.tar.gz
cd dcp-standalone-1.0.0-release-x86_64
```

#### 5.2 创建专用用户（推荐）

```bash
# 创建系统用户（不可登录）
sudo useradd -r -s /sbin/nologin -d /opt/dcp dcp
```

#### 5.3 执行安装

```bash
# 以 /opt 为父前缀，安装到 /opt/dcp
sudo ./install.sh --package /tmp/dcp-standalone-1.0.0-release-x86_64.tar.gz --prefix /opt --force

# 以 /home/dcp/app 为父前缀，安装到 /home/dcp/app/dcp
sudo ./install.sh --package /tmp/dcp-standalone-1.0.0-release-x86_64.tar.gz --prefix /home/dcp/app --force
```

#### 5.4 设置权限

```bash
# 将安装目录所有权赋予 dcp 用户
sudo chown -R dcp:dcp /opt/dcp

# 确保可执行文件有执行权限
sudo chmod +x /opt/dcp/bin/*
sudo chmod +x /opt/dcp/libexec/*
```

#### 5.5 安装后目录结构

```
/opt/dcp/
├── bin/
│   ├── dcp_standalone
│   ├── dcp-plugins
│   ├── start.sh
│   ├── stop.sh
├── lib/
│   └── ... (共享库)
├── systemd/
│   └── dcp.service
├── conf/
│   └── dcp.yaml
├── data/
│   └── plugin.db
├── plugins/models/
│   ├── bin/
│   ├── installed/
│   ├── logs/
│   └── run/
├── install_manifest.txt          # 安装清单（卸载时使用）
├── docs/
├── install.sh
└── uninstall.sh
```

---

### 6. 配置调整

#### 6.1 主配置文件

编辑 `/opt/dcp/conf/dcp.yaml`：

```yaml
# Standalone 进程配置
standalone:
  port: 8710                   # HTTP 服务端口
  plugin_runtime_database_path: "data/plugin_runtime.db"
  allowed_plugin_endpoint_hosts: []

# 插件配置
plugin:
  worker_endpoint: "127.0.0.1:8710"

# 日志配置
logging:
  level: "INFO"                # 日志级别：DEBUG / INFO / WARNING / ERROR
  max_size: 52428800
  max_files: 5
  console: false
```

#### 6.2 自定义端口

```bash
# 方式 1：直接修改 dcp.yaml
sudo sed -i 's/port: 8710/port: 8720/' /opt/dcp/conf/dcp.yaml

# 方式 2：通过环境变量（仅 start.sh 模式生效）
DCP_PORT=8720 /opt/dcp/bin/start.sh s

# 方式 3：systemd 模式 - 修改 service 文件中的环境变量
sudo systemctl edit dcp-standalone.service
# 添加：
# [Service]
# Environment="DCP_PORT=8720"
```

#### 6.3 安装模型包

由外部发布流程解压并审核模型包，再放入 `plugins/models/installed/`：

```bash
cp -a my-model-v1.0.0 /opt/dcp/plugins/models/installed/
/opt/dcp/bin/dcp-plugins verify
/opt/dcp/bin/dcp-plugins restart
```

Worker/Standalone 不直接拉起插件。`start.sh` 统一管理 dcp-model-ctl，后者为每个已安装模型启动
`dcp_model_host`，插件随后主动注册并续租。

#### 6.4 跨主机安全

DCP 不在应用层提供控制链路认证，跨主机部署须由外部传输代理承担安全责任：

- 为 Worker 配置最小 `allowed_plugin_endpoint_hosts`，不要允许云元数据地址或无边界网段。
- 跨主机链路通过 mTLS sidecar 加密与对端身份校验，DCP 进程只监听回环地址；证书轮换使用双信任窗口。

详细部署前提与 Handshake/endpoint 策略见本文「插件注册与控制面部署安全」一节。

---

### 7. 运行

#### 7.1 手动运行（调试/非 systemd 环境）

```bash
# 启动 Standalone（前台运行，Ctrl+C 停止）
/opt/dcp/bin/start.sh s

# 另开终端，启动所有插件
/opt/dcp/bin/dcp-plugins start

# 查看插件状态
/opt/dcp/bin/dcp-plugins status

# 停止
/opt/dcp/bin/dcp-plugins stop
/opt/dcp/bin/stop.sh
```

`start.sh s` 内置了异常自动重启（指数退避），可通过环境变量控制：

| 环境变量 | 默认值 | 说明 |
|---|---|---|
| `DCP_NO_AUTO_RESTART` | `0` | 设为 `1` 禁用自动重启 |
| `DCP_MAX_RESTART` | `5` | 最大重启次数 |
| `DCP_RESTART_DELAY_S` | `1` | 初始重启延迟（秒），指数退避 |

#### 7.2 插件管理

```bash
/opt/dcp/bin/dcp-plugins start     # 启动所有插件（已运行的跳过）
/opt/dcp/bin/dcp-plugins stop      # 停止所有插件
/opt/dcp/bin/dcp-plugins status    # 查看运行状态
/opt/dcp/bin/dcp-plugins restart   # 重启所有插件
/opt/dcp/bin/dcp-plugins watch     # 守护模式：持续监控，异常自动重启
```

`status` 输出的 `PLUGINID` 通过当前进程的 `instance_id` 从 `data/plugin_runtime.db` 读取；插件尚未注册或运行态记录不可读时显示 `-`。

---

### 8. systemd 服务化（生产推荐）

systemd 方式相比手动 `start.sh` 的优势：

| 特性 | systemd | start.sh |
|---|---|---|
| 脱离终端运行 | ✅ 原生支持 | ❌ 需 nohup & |
| 崩溃自动重启 | ✅ `Restart=on-failure` | ✅ while 循环（shell 层） |
| 开机自启 | ✅ `systemctl enable` | ❌ 需手动配置 rc.local |
| 日志管理 | ✅ journald 自动收集 | ❌ 需自行重定向 |
| 进程生命周期 | ✅ 统一管理 | ⚠️ 需多脚本配合 |
| 启动依赖 | ✅ `After`/`Requires` | ❌ 需手动 sleep |

#### 8.1 安装 systemd 服务

```bash
# 拷贝 service 文件到 systemd 目录
sudo cp /opt/dcp/systemd/*.service /etc/systemd/system/

# 重载 systemd 配置
sudo systemctl daemon-reload
```

#### 8.2 启动服务

```bash
# 启动 Standalone（会自动触发 ExecStartPre 预解压插件）
sudo systemctl start dcp-standalone

# 确认 Standalone 就绪后启动插件守护
sudo systemctl start dcp-plugins

# 查看状态
sudo systemctl status dcp-standalone dcp-plugins
```

#### 8.3 设置开机自启

```bash
sudo systemctl enable dcp-standalone
sudo systemctl enable dcp-plugins

# 验证已启用
systemctl is-enabled dcp-standalone dcp-plugins
# 输出：enabled
#       enabled
```

#### 8.4 日常管理

```bash
# 查看状态
systemctl status dcp-standalone dcp-plugins

# 停止服务
sudo systemctl stop dcp-plugins      # 先停插件
sudo systemctl stop dcp-standalone   # 再停主进程

# 重启服务
sudo systemctl restart dcp-standalone
sudo systemctl restart dcp-plugins

# 查看实时日志
journalctl -u dcp-standalone -f
journalctl -u dcp-plugins -f

# 查看最近 100 行日志
journalctl -u dcp-standalone -n 100

# 查看本次启动以来的日志
journalctl -u dcp-standalone -b

# 查看指定时间段日志
journalctl -u dcp-standalone --since "2026-06-25 10:00:00" --until "2026-06-25 12:00:00"
```

#### 8.5 服务依赖关系

```
multi-user.target
  └── dcp-standalone.service    (Restart=on-failure)
        └── dcp-plugins.service  (Requires + BindsTo, Restart=on-failure)
```

- `dcp-plugins` 依赖 `dcp-standalone`，Standalone 先于插件启动
- `BindsTo`：Standalone 停止时，插件服务自动停止
- 两个服务都配置了 `Restart=on-failure`，异常退出 5 秒后自动重启
- 60 秒内最多重启 5 次（防止无限重启耗尽资源）

#### 8.6 自定义 systemd 配置

```bash
# 覆盖默认配置（不修改原文件）
sudo systemctl edit dcp-standalone.service

# 例如修改端口：
# [Service]
# Environment="DCP_PORT=8720"

# 修改后重载并重启
sudo systemctl daemon-reload
sudo systemctl restart dcp-standalone
```

---

### 9. 健康验证

#### 9.1 进程检查

```bash
# systemd 模式
systemctl is-active dcp-standalone dcp-plugins
# 预期输出：active active

# 手动模式
pgrep -a dcp_standalone
pgrep -a dcp_plugin_host
```

#### 9.2 端口检查

```bash
# 确认 Standalone HTTP 端口在监听
ss -tlnp | grep 8710
# 预期输出：LISTEN  0  4096  0.0.0.0:8710  ...  dcp_standalone

# 确认插件端口在监听（从 8721 开始递增）
ss -tlnp | grep dcp_plugin_host
```

#### 9.3 API 功能验证

```bash
# 基础连通性
curl http://127.0.0.1:8710/

# 查询可用算法
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
# 预期：返回已注册的算法列表

# 查询模型元数据
curl http://127.0.0.1:8710/api/dcp/v1/models
# 预期：返回 ZIP 插件的 model_info.json 内容

# 提交计算作业
curl -X POST "http://127.0.0.1:8710/api/dcp/v1/plugins/<route_key>/calculate" \
  -H "Content-Type: application/json" \
  -d '{
    "freq": 100
  }'
```

#### 9.4 崩溃恢复验证

```bash
# 模拟 Standalone 崩溃
sudo kill -SEGV $(pgrep dcp_standalone)

# 等待 6 秒后检查是否自动恢复
sleep 6
systemctl is-active dcp-standalone
# 预期输出：active

# 查看重启日志
journalctl -u dcp-standalone -n 20 | grep -i "restart\|start"
```

#### 9.5 共享库兼容性诊断

```bash
# 检查 .so 文件与当前 CPU 的指令集兼容性
```

---

### 10. 升级

#### 10.1 systemd 模式升级

```bash
# 1. 停止服务
sudo systemctl stop dcp-plugins
sudo systemctl stop dcp-standalone

# 2. 备份当前版本
sudo cp -r /opt/dcp /opt/dcp.bak.$(date +%Y%m%d)

# 3. 解压新版本
cd /tmp
tar -xzf dcp-standalone-2.0.0-release-x86_64.tar.gz
cd dcp-standalone-2.0.0-release-x86_64

# 4. 覆盖安装
sudo ./install.sh --package /tmp/dcp-standalone-2.0.0-release-x86_64.tar.gz --prefix /opt/dcp --force

# 5. 恢复自定义配置（如有）
sudo cp /opt/dcp.bak.20260625/conf/dcp.yaml /opt/dcp/conf/dcp.yaml

# 6. 恢复权限
sudo chown -R dcp:dcp /opt/dcp

# 7. 启动服务
sudo systemctl start dcp-standalone
sudo systemctl start dcp-plugins

# 8. 验证
systemctl status dcp-standalone dcp-plugins
curl http://127.0.0.1:8710/api/dcp/v1/algorithms

# 9. 确认无问题后清理备份
sudo rm -rf /opt/dcp.bak.20260625
```

#### 10.2 回滚

```bash
sudo systemctl stop dcp-plugins dcp-standalone
sudo rm -rf /opt/dcp
sudo mv /opt/dcp.bak.20260625 /opt/dcp
sudo systemctl start dcp-standalone dcp-plugins
```

---

### 11. 卸载

```bash
# 1. 停止 systemd 服务
sudo systemctl stop dcp-plugins dcp-standalone 2>/dev/null || true
sudo systemctl disable dcp-plugins dcp-standalone 2>/dev/null || true
sudo rm -f /etc/systemd/system/dcp-standalone.service
sudo rm -f /etc/systemd/system/dcp-plugins.service
sudo systemctl daemon-reload

# 2. 使用卸载脚本清理文件
sudo /opt/dcp/uninstall.sh --prefix /opt/dcp --force

# 3. 删除用户（可选）
sudo userdel dcp 2>/dev/null || true
```

卸载脚本根据安装时生成的 `install_manifest.txt` 逐文件清理；卸载前应单独备份 `data/plugin.db` 与
`plugins/models/installed/` 中的业务数据。

---

### 12. 排障

#### 12.1 服务启动失败

```bash
# 查看详细日志
journalctl -u dcp-standalone -n 50 --no-pager

# 常见原因：
# - 端口被占用：修改 dcp.yaml 中的 standalone.port
# - 配置文件语法错误：检查 YAML 格式
# - 权限不足：检查 /opt/dcp 目录属主是否为 dcp
```

#### 12.2 插件无法启动

```bash
# 检查插件目录结构
ls -la /opt/dcp/plugins/<plugin-name>/

# 必须包含：
# - plugin.yaml（算法声明）
# - lib/*.so（算法动态库）
# 或
# - model_info.json（ZIP 插件元数据）

# 查看插件日志
journalctl -u dcp-plugins -n 50 --no-pager

# 手动测试插件启动
/opt/dcp/bin/dcp-plugins start
/opt/dcp/bin/dcp-plugins status
```

#### 12.3 端口冲突

```bash
# 查看端口占用
ss -tlnp | grep -E "8710|8721|8722|8723"

# 修改 Standalone 端口
sudo sed -i 's/port: 8710/port: 8720/' /opt/dcp/conf/dcp.yaml
sudo systemctl restart dcp-standalone
```

#### 12.4 共享库缺失

```bash
# 检查二进制依赖
ldd /opt/dcp/bin/dcp_standalone | grep "not found"

# 如果有 "not found"，说明打包时依赖收集不完整
# 临时解决：手动补充 LD_LIBRARY_PATH
# 永久解决：重新在编译机上打包（确保 Conan 构建产物完整，conanrun.sh 可解析传递依赖）
```

#### 12.5 systemd 无限重启

```bash
# 如果服务反复崩溃重启，先停止服务排查
sudo systemctl stop dcp-standalone

# 手动前台运行查看错误
cd /opt/dcp
LD_LIBRARY_PATH=/opt/dcp/lib ./bin/dcp_standalone --config=conf/dcp.yaml

# 根据错误输出修复后重新启动
sudo systemctl start dcp-standalone
sudo systemctl reset-failed dcp-standalone  # 重置失败计数
```

#### 12.6 日志级别调整

```bash
# 临时调整（重启后恢复）
sudo sed -i 's/level: "INFO"/level: "DEBUG"/' /opt/dcp/conf/dcp.yaml
sudo systemctl restart dcp-standalone

# 查看 DEBUG 日志
journalctl -u dcp-standalone -f
```

---

### 快速参考卡片

```bash
# === 编译机 ===
./scripts/build/package.sh standalone release             # 打包
scp build/dist/dcp-standalone-*.tar.gz user@target:/tmp/        # 传输

# === 目标机器 ===
sudo useradd -r -s /sbin/nologin -d /opt/dcp dcp          # 创建用户
cd /tmp && tar -xzf dcp-standalone-*.tar.gz                # 解包
cd dcp-standalone-*                                        #
sudo ./install.sh --package /tmp/dcp-standalone-*.tar.gz --prefix /opt/dcp --force  # 安装
sudo chown -R dcp:dcp /opt/dcp                            # 授权
sudo cp /opt/dcp/systemd/*.service /etc/systemd/system/   # 注册服务
sudo systemctl daemon-reload                              # 重载
sudo systemctl enable dcp-standalone dcp-plugins          # 开机自启
sudo systemctl start dcp-standalone dcp-plugins           # 启动

# === 验证 ===
systemctl status dcp-standalone dcp-plugins               # 状态
curl http://127.0.0.1:8710/api/dcp/v1/algorithms          # API 测试
journalctl -u dcp-standalone -f                           # 日志
```
