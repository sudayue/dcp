# 北向 HTTP 并发模型演进备忘（bthread 化方向）

| 项 | 内容 |
|------|------|
| 性质 | 架构演进备忘（决策参考），非执行计划 |
| 记录日期 | 2026-08-23 |
| 基线 | 分支 2.2.0，提交 aae2f1e（H-2 修复：线程池配置化 + 在途上限）之后 |
| 结论先行 | 技术可行且改动面可控（HttpGateway 传输无关可复用）；**当前规模不做**，见 §5 触发条件 |

## 1. 背景与现状

R10 将北向 HTTP 从 brpc 切换为 cpp-httplib + nlohmann/json（动机：北向无 Proto、
HttpGateway 成为纯 JSON 转换层）。cpp-httplib 是 thread-per-request 模型，
带来一个硬约束：**一个"正在等待 Worker 计算结果"的请求必须占用一个系统线程**，
占用时长最长为 `master.channel.timeout_ms`（默认 120s）。

H-2 修复（aae2f1e）在现有模型内做了容量治理：

- `master.http.worker_threads`（默认 32）：北向线程池显式配置，
  经 `HttpServer` 构造参数 → `new_task_queue` → `httplib::ThreadPool`；
- `master.max_inflight_calculations`（默认 16）：`JobService::Calculate` 入口
  非阻塞原子闸门，超限立即返回 503 kUnavailable，保护探针与短请求线程余量。

该组合解决的是"少量慢请求拖瘫探针"的可用性问题；**不改变**"并发等待数 ≈ 线程数"
这一模型约束。本备忘讨论的即是解除该约束的演进路径。

## 2. 当前模型的硬约束

```
httplib 线程：收请求 → brpc 调 Worker →【阻塞等待，最长 120s】→ 写响应 → 归还线程
                                ↑
                     等待期间线程无任何产出，纯阻塞
```

推论：

1. 在途同步计算数 N 需要 N 个线程；每线程默认栈 8MB，千级线程内存与内核
   调度开销显著恶化（1~2 千线程后吞吐不升反降）；
2. httplib 的读写超时只约束 socket IO，不约束 handler 执行时长，
   因此无法用超时配置缩短占用；
3. Master 侧并发上限不产生计算能力：真实并发能力 = Σ(各 Worker max_concurrency)，
   Master 上限只决定过载请求"死在系统里（排队超时）还是死在门口（快速 503）"。

## 3. 已排除的路径：向 cpp-httplib 内嵌 bthread

bthread 是协作式 M:N 协程：只有阻塞点本身是 bthread 原语（bthread_usleep、
bthread::Mutex、brpc EventDispatcher 的 fd_wait）时，bthread 才会挂起并让出底层
pthread。普通阻塞系统调用（recv/send/std::mutex）会把承载的 pthread 整个阻塞，
bthread 调度器无感知，协程化失效。httplib 全链路是同步阻塞代码，因此：

| 尝试 | 死因 |
|------|------|
| handler 内启动 bthread，httplib 线程 join | join 期间 pthread 照样被占，占线程本质未变 |
| 对 Worker 的 brpc 调用改 done 回调，线程先返回 | httplib 无异步响应 API：handler 返回即写响应，请求随之终结 |
| 自定义 TaskQueue，将连接处理投给 bthread | **更糟**：bthread worker pthread 池默认仅 CPU 核数，被 httplib 同步 recv 阻塞后整个 bthread 调度瘫痪 |

结论：httplib 与 bthread 的结合没有增量改造空间；要 bthread 化必须换网络层实现。

## 4. 推荐演进方案：北向换用 brpc 原生 HTTP

brpc 内置 HTTP 服务能力（restful 路由、任意 method、body 可为原始 JSON 字节，
**不要求 proto 定义北向合同**，R10 的"北向无 Proto"收益可保留），且整条链路
跑在 bthread + EventDispatcher 上：等待 Worker 时挂起 bthread、不占 pthread，
万级在途只需核数级系统线程。

改动面评估（HttpGateway 传输无关是关键前提）：

| 层 | 改动 |
|------|------|
| `src/master/Http/HttpGateway` | 不动（复用其路由/JSON/错误码转换） |
| `src/master/Http/HttpServer` | 重写为 brpc HTTP 服务封装（含 /status 探针对接） |
| `src/master/App/MasterApp` 装配 | 约 4 行 |
| `JobService` 在途闸门 | 保留（过载快速失败语义仍有价值），"保护线程池"职责消失 |
| 测试 | MasterHttpServiceTest 与 e2e 均为 HTTP 黑盒，响应合同不变则基本不动 |

## 5. 触发条件（满足其一再启动）

1. 同步 calculate 在途并发需要超过约 500~1000，且调大线程池的内存/调度
   开销被实测证实不可接受；
2. 出现"线程池内存或上下文切换成为 Master 瓶颈"的 profiling 证据；
3. 客户端无法改造为异步作业模式，且同步长请求量级持续增长。

不满足触发条件时，按 §6 阶梯逐级处置即可。

## 6. 优先级阶梯（演进前的替代手段，按成本排序）

1. **异步作业接口承载长任务**（零开发）：`POST /api/dcp/v1/plugins/{route_key}/jobs`
   + 轮询查询，语义上即为长任务设计，无占线程等待问题；
2. **按集群规模调大配置**（零开发）：
   `max_inflight_calculations ≈ Σ(Worker max_concurrency) + 少量余量`，
   `http.worker_threads ≈ max_inflight + 16~32`；
3. **框架级演进**（本备忘 §4）：仅在 §5 触发条件成立时启动。

## 7. 代码位置索引

- 线程池配置：`src/master/Http/HttpServer.cpp`（构造函数 `new_task_queue`）
- 在途闸门：`src/master/Job/JobService.cpp`（`Calculate`，原子 CAS + RAII 释放）
- 配置解析与校验：`src/master/App/MasterConfig.cpp`、`config/dcp.yaml`（master 段）
- 传输无关网关：`src/master/Http/HttpGateway.h/.cpp`
- 默认值定义：`src/master/App/MasterApp.h`（`kDefaultMasterHttpWorkerThreads = 32`）、
  `src/master/Job/JobService.h`（`maxInflightCalculations = 16`）
