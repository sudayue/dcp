# DCP 系统架构

## 进程与职责

DCP 使用 Master + Worker + Plugin Process 三层架构：

| 进程 | 职责 |
|---|---|
| Master | 接收北向 HTTP/RPC 作业请求，维护作业生命周期，聚合 Worker 插件快照，并只向持有目标插件的 Worker 分发 |
| Worker | 接收插件自注册，反向 Handshake 验证，维护实例租约和实时路由，转发 Execute |
| Plugin Process | 独立实现 PluginRuntimeService，封装算法并主动向 Worker 注册、续租、注销 |
| Standalone | 同进程组合 JobManager 与 WorkerComponent，仍由外部插件进程主动注册 |

Worker 不扫描目录、不解压插件，也不拉起插件进程。插件进程由 systemd、Kubernetes 或部署脚本启动和重启。

```mermaid
flowchart LR
    Client -->|JobRequest: plugin_id 或 Model ID| Master
    Master -->|按 plugin_id 选择 endpoint| WorkerA[Worker A]
    Master -->|按 plugin_id 选择 endpoint| WorkerB[Worker B]
    WorkerA -->|PluginExecuteRequest| PluginX[Plugin X]
    WorkerB -->|PluginExecuteRequest| PluginY[Plugin Y]
    PluginX -->|注册/续租/注销| WorkerA
    PluginY -->|注册/续租/注销| WorkerB
    WorkerA -->|完整插件快照| Master
    WorkerB -->|完整插件快照| Master
```

## 身份与路由

- `plugin_id` 是稳定插件身份。ModelManager 模型插件可由规范化 `model_info.json` 生成该标识。
- Model ID 是 ModelManager 插件专属的外部路由标识，来自 `PROPOGATION.json`。Master 的 `ModelIndex`
  在创建作业前将其解析为 `plugin_id`，后续执行链路只按 `plugin_id` 路由。
- PluginHost 类型插件没有 Model ID，也不会进入 `ModelIndex`；它们只按 `plugin_id` 路由。
- `instance_id` 标识一次插件进程启动；`generation + lease_token` 标识 Worker 接受的当前代次。
- Worker 的执行、健康驱逐、续租和注销均做条件比较，旧实例不能删除替代实例。
- Master 使用 `plugin_id → WorkerInstance[]` 目录和 endpoint 直连 Channel，不使用跨 Worker 的盲目全局轮询。

JobManager 只依赖 `ExecutionPort`、`ModelIndex` 和 `PluginAvailabilityView` 三个应用接口。
分布式部署由 `WorkerDirectory + RemoteJobExecutor` 实现这些能力；Standalone 由
`WorkerComponentAdapter` 适配本地 WorkerComponent，因此 JobManager 内没有部署模式判断。

## 插件注册与租约

```mermaid
sequenceDiagram
    participant P as Plugin
    participant W as Worker
    participant M as Master
    P->>W: RegisterModel + instance + endpoint + HMAC
    W->>P: Handshake(expected identity)
    P-->>W: protocol/plugin/instance/version/algorithms/digest
    W-->>P: generation + lease_token + ttl
    W->>M: ReportWorkerSnapshot(revision, full plugins)
    loop ttl/3 ± jitter
        P->>W: RenewModel + lease identity + HMAC
    end
    P->>W: UnregisterModel + lease identity + HMAC
```

Handshake 严格核对协议版本、plugin id、instance id、版本、算法集合和 metadata digest。实时可用性只由未过期内存租约决定；SQLite 只保存展示元数据，数据库历史行不会恢复成路由。

## 重启收敛

### Worker 重启

```mermaid
sequenceDiagram
    participant P as Plugin
    participant W as New Worker
    participant M as Master
    P->>W: RenewModel(old generation)
    W-->>P: lease missing
    P->>W: full RegisterModel
    W-->>P: new generation/token
    W->>M: full snapshot with new worker_instance_id
```

### Master 重启

```mermaid
sequenceDiagram
    participant W as Worker
    participant M as New Master
    W->>M: periodic full snapshot
    M-->>W: new master_epoch
    Note over M: rebuild plugin-aware directory
```

快照 revision 在单个 Worker 实例内单调递增；重复 revision 幂等，旧 revision 被拒绝。快照超过 TTL 后不参与调度。

## 插件实现模式

1. ZIP 模型：`dcp_model_manager` 加载 `model_info.json + lib/*.so`。新模型使用 [纯 C ABI v1](model-abi-v1.md)。
2. IPlugin 模型：`dcp_plugin_host` 加载 `plugin.yaml + IPlugin .so`。C++ 对象 ABI 只支持相同工具链。

两种模式都运行在独立进程，默认串行执行，并限制等待队列、请求载荷和结果大小。RPC 超时不能安全取消已进入第三方本地代码的线程；永久阻塞由进程监督器探测并重启。

## 安全

Plugin→Worker 和 Worker→Master 控制请求使用可配置 HMAC-SHA256、时间窗与一次性 nonce。Worker 在反连前按回环、精确主机、IPv4 CIDR 或 DNS 后缀白名单校验 advertised endpoint。跨主机部署的加密与工作负载身份由 mTLS sidecar 承担，详见 [插件安全](plugin-security.md)。

## 可观测性

brpc `/vars` 暴露 `dcp_plugin_*` 指标，包括注册/续租、鉴权、端点、Handshake、驱逐、快照、路由失配、重试、传输错误、超时、队列拒绝、执行错误、元数据降级、实时 Worker/插件/执行数及注册、Handshake、执行延迟。

结构化日志至少带入适用的 `request_id`、`plugin_id`、`instance_id`、`worker_instance_id`、`generation`、`endpoint`、`revision`、`error_code`。禁止记录完整 payload、HMAC、nonce 或 lease token。
