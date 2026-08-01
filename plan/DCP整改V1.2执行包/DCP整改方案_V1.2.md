# DCP 整改方案 V1.2

> **代码基线**：Git commit `0c750a0a8df9c8c832294c0e595e83dd1dfc5085`
> **分支**：`2.1.1`
> **Tree**：`ddc4a5a06521683ea6715e32ff89d2e35568d73d`
> **tracked files**：448
> **基线测试**：由 F00 在固定 commit 上重新执行并记录
> **当前执行依据**：本 V1.2 执行包
> **旧 V1.0/V1.1、R00–R12、P00–P12**：只作为历史问题来源，不作为实现合同

---

# 1. 整改目标

V1.2 的目标不是扩大框架，而是降低理解和维护成本：

```text
新维护者能够沿目录直接找到业务入口
同一状态只在一个模块中保存
进程边界和进程内边界清晰
单一实现不建立接口
单一使用者不建立独立辅助模块
App 只组装，不实现业务
RPC 类只适配协议，不保存状态
每一步可构建、可测试、可回滚
```

最终主要模块数量：

```text
Master
    MasterApp
    HttpGateway
    JobRegistry
    JobService
    WorkerService
    WorkerReportRpc
    WorkerTaskClient
    RuntimeDb

Worker
    WorkerApp
    MasterSession
    PluginDirectory
    PluginService
    PluginClient
    PluginRegistrationRpc
    TaskService
    TaskRpc

Plugin Process
    PluginIdentityResolver
    PluginRuntime
    RegistrationSession
    ModelExecutor
    HostExecutor
    ModelHostApp
    PluginHostApp

Standalone
    StandaloneApp
```

---

# 2. 不纳入 V1.2 的设计

明确不实现：

```text
Worker 内 PluginSupervisor
DCP 内双层进程守护
动态端口扫描
远程启动 Plugin
C++ dcpctl
dcp-query
dcp-admin
DcpControl
ProcessBackend
运行状态恢复数据库
Job 持久化 Repository
全项目 namespace 重写
合并 dcp_model_host 与 dcp_plugin_host
```

进程重启交给：

```text
systemd
Docker
外部编排系统
```

DCP 只负责业务状态和优雅生命周期。

---

# 3. 最新代码主要问题

完整问题见 `DCP综合问题清单_V1.2.csv`，共分为七类。

## 3.1 Common 与协议

```text
注册和 Snapshot 字段重复
route/version/digest/model_info 多处表达
PID 尚未完整贯通
common/Callback.h 不是公共能力
跨进程类型可能重复定义
```

整改：

```text
F01 先新增最终字段
F02–F10 迁移调用方
F11 reserved 旧字段
进程间只保留 Proto
```

## 3.2 Plugin 身份与进程

```text
当前基线已删除 PluginCatalog，但 ModelRegistry、HostRegistry 仍重复身份规则且缺少统一入口
ModelPackageParser、ModelLoader、ModelExecutionRuntime 层次过多
PluginManifestLoader、HostRegistry、PluginHostService 层次过多
Model/Host Runtime RPC 重复
同步和异步容量分离
```

整改：

```text
PluginIdentityResolver
Executor/ModelExecutor
Executor/HostExecutor
PluginRuntime
RegistrationSession
```

## 3.3 Worker Plugin

```text
PluginRegistry、Directory、Manager、PluginRuntimeStore 平行
Health、Snapshot、Validator 过度拆分
PluginRoute 混合多个生命周期概念
Client 和 ChannelPool 分离无价值
```

整改：

```text
PluginDirectory：吸收并删除 PluginRuntimeStore，成为唯一状态
PluginService：完整用例和健康线程
PluginClient：唯一 RPC Client
PluginRegistrationRpc：唯一注册边界
```

## 3.4 Worker Task

```text
Capacity、Coordinator、Executor、RPC Service 状态分散
异常路径可能遗留 dispatching 或 permit
Stop 终态不完整
callback 绑定依赖时序
```

整改：

```text
TaskService：状态、容量、执行、轮询、终态
TaskRpc：Ready Gate 和 Proto Adapter
```

## 3.5 Worker 到 Master

```text
MasterControlClient、SnapshotReporter、SnapshotState、
JobEventDispatcher、RegistrationRecovery 生命周期复杂
```

整改：

```text
MasterSession：
    注册
    完整 Snapshot
    JobEvent 队列
    重试
    flush
    注销
```

## 3.6 Master

```text
WorkerDirectory、WorkerRouter、SessionInvalidator、ChannelPool 过碎
WorkerExecutionPort 主要服务 Standalone 特殊路径
WorkerControlGateway 命名误导
JobRegistry 保存 Proto
JobManager 名称宽泛
异步 Start 超时被当作确定失败，可能产生孤儿执行
缺少稳定运维投影
```

整改：

```text
WorkerService
WorkerReportRpc
WorkerTaskClient
JobRegistry
JobService
RuntimeDb
```

`JobService` 对 Start 的不确定结果只保存有界、可回收的对账命令；Job 状态仍以 `JobRegistry` 为唯一权威。重试固定使用原 `WorkerSession + jobId`，不得换 Worker。

Standalone 通过 localhost 正式 Worker RPC，不建立本地 Port 实现。

## 3.7 App 与部署

```text
Config 和 App 位于根目录
Main 仍承担部分配置和组装
dcp-model-ctl 包含大量业务
Shell 维护 PID、端口、重启和状态
```

整改：

```text
App/<Process>Config
App/<Process>App
根目录只留 Main
薄 dcpctl/start/stop
固定 Plugin 实例配置
RuntimeDb 查询
```

---

# 4. 状态权威

| 事实 | 唯一权威 |
|---|---|
| Plugin 静态 ID、名称、版本、enabled | `plugin.db` |
| Plugin Process 契约和执行适配 | `ModelExecutor/HostExecutor` |
| Plugin Process Execution | `PluginRuntime` |
| Worker 当前 Plugin 实例、租约、健康、路由 | `PluginDirectory` |
| Worker Task、容量、轮询、终态 | `TaskService` |
| Worker 与 Master 会话和上报队列 | `MasterSession` |
| Master 当前 Worker 集群、路由、负载 | `WorkerService` |
| Master Job | `JobRegistry` |
| 本机运维查询 | `RuntimeDb` |
| OS 进程事实 | systemd 或精确 PID |

任何模块不得保存另一权威状态的副本用于业务决策。

允许的 Projection：

```text
PluginDirectory → MasterSession Snapshot
WorkerService → RuntimeDb
```

Projection 不能反向读取。

---

# 5. 调用方向

```text
HttpGateway
  → JobService
      → JobRegistry
      → WorkerService.Select
      → WorkerTaskClient
          → Worker TaskRpc
              → TaskService
                  → PluginService
                      → PluginDirectory
                      → PluginClient
                          → PluginRuntime
                              → PluginExecutor
```

上报：

```text
TaskService
  → MasterSession.Publish
      → WorkerReportRpc
          → JobRegistry

PluginDirectory + TaskService
  → MasterSession Snapshot
      → WorkerReportRpc
          → WorkerService
              → RuntimeDb
```

禁止反向依赖：

```text
RuntimeDb → WorkerService
JobRegistry → WorkerTaskClient
PluginDirectory → TaskService
PluginRuntime → plugin.db
common → master/worker/plugins
```

---

# 6. 目录设计

目标完整结构见：

```text
DCP目标源码结构与模块职责_V1.2.md
DCP最终目录快照_V1.2.txt
```

目录规则：

```text
根目录：
    Main.cpp
    CMakeLists.txt
    README.md
    进程专用 Proto（如 Master HTTP）

App/：
    Config
    App
    生命周期

业务目录：
    一个完整业务模块
    不为每个类增加一层目录

Executor/：
    只用于 Model/Host 的具体 ABI 适配器
```

---

# 7. 接口和协议

不可变接口见：

```text
DCP数据结构与接口合同_V1.2.md
```

重点固定：

```text
WorkerService 公开接口
WorkerTaskClient 具体类
JobRegistry/JobService
PluginDirectory/PluginService
TaskService/TaskRpc
MasterSession
PluginExecutor/PluginRuntime
ModelExecutor/HostExecutor
RuntimeDb Schema
Proto 字段号和 reserved
```

Agent 不得自行把已合并模块重新拆开。

---

# 8. 实施策略

V1.2 使用 F00–F12。

关键策略：

## 8.1 Proto 两阶段迁移

```text
F01：
    只新增字段
    旧字段继续存在
    保持当前调用可编译

F11：
    所有调用方迁移后
    删除旧字段并 reserved
```

避免一个阶段同时修改所有进程。

## 8.2 先具体执行器，再 Runtime

```text
F02：
    Resolver
    ModelExecutor
    HostExecutor

F03：
    PluginRuntime
    RegistrationSession
```

避免 Runtime 同时处理包解析重构。

## 8.3 Worker 从下到上

```text
F04 Plugin
F05 Task
F06 MasterSession
```

先稳定本机状态，再稳定对 Master 上报。

## 8.4 Master 从 Worker 到 Job

```text
F07 Worker
F08 Job/Http/RuntimeDb
```

先稳定集群状态和 Worker 调用，再处理北向用例。

## 8.5 最后 App 和部署

```text
F09 App/Config/Standalone
F10 dcpctl/部署
F11 构建/协议/文档
F12 发布
```

---

# 9. 文件变更约束

`DCP文件变更白名单_V1.2.csv` 包含：

```text
阶段
动作
源路径
目标路径
目的
```

执行动作数量：

```text
464 条
```

每阶段快照从基线 commit 的 448 个 tracked files 累计计算。

禁止：

```text
白名单外修改
改变目标路径
增加 Legacy/New/V2
保留旧类兼容包装
为了单测污染生产接口
```

---

# 10. 质量标准

## 10.1 头文件

```text
只暴露业务需要的类型和接口
不暴露线程、Channel、SQL、Proto 转换细节
Core 头不 include Proto
使用前置声明降低耦合
```

## 10.2 实现

```text
锁内不执行 RPC 或 callback
Stop 幂等
线程可退出和 join
异常路径恢复状态
错误包含可诊断信息
```

## 10.3 命名

```text
名称短且表达业务
不使用长句式测试名替代职责
不引入 Manager/Port/Backend 等无必要抽象
```

## 10.4 测试

```text
正常路径
边界
异常
并发
停止
重启
协议兼容
投影失败隔离
```

---

# 11. 发布完成标准

V1.2 完成必须同时满足：

```text
最终目录快照一致
白名单外变更为零
Debug/Release 全部通过
空 Conan 缓存断网构建通过
关键并发测试 100 次
全量测试多轮稳定
Standalone E2E
Distributed E2E
安装/升级/卸载
RuntimeDb 三态正确
包内 sqlite3
Worker 不链接 SQLite
无旧生产类和旧运行脚本
无新增 warning
```

未满足任意一项，不得标记 F12 ACCEPTED。
