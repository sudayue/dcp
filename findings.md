# DCP 中优先级整改：研究发现（findings）

> 来源：2026-08-23 全量架构审查报告 + H-1～H-7 整改过程中的新发现。
> 本文件只存事实与代码位置；计划与状态见 task_plan.md。

## 一、运行层问题定位

### M-1 超时一刀切逐出 Worker
- `src/master/Worker/WorkerClient.cpp:69-71`：所有 `controller.Failed()`（含 120s ETIMEDOUT）映射 `kTransportFailure`
- `src/master/Job/JobService.cpp:101-103`：kTransportFailure → `InvalidateSession` 整实例移除
- 后果：单次慢响应的健康 Worker 被逐出，触发重注册 churn
- brpc 错误码区分点：`controller.ErrorCode()` 返回 `EFAILEDSOCKET`/`ETIMEDOUT` 等，可据此分流

### M-2 WorkerClient Channel 无淘汰
- `src/master/Worker/WorkerClient.h:45`：m_channels 无 Remove API
- 对照实现：`src/worker/Plugin/PluginClient.cpp:104-114` 有完整 RemoveChannel/ClearChannels
- 联动缺失点：`WorkerService::InvalidateSession`（WorkerService.cpp:241-257）逐出后不通知客户端

### M-3 PluginService 请求路径全表扫描
- 六个入口均先调 ExpireHeartbeats()：PluginService.cpp:81,94,115,121,127,151
- 每次为 O(N) 实例遍历 + 目录锁两次获取；后台 1s 清扫已存在（RunExpiryLoop:160）
- SelectInstance 内部已有心跳过滤（PluginDirectory.cpp:171），死实例不会被选中——前置扫描对正确性非必需

### M-4 ApplyPluginReport 全局锁内 O(W×P)
- `src/master/Worker/WorkerService.cpp:153-163`：与 ReserveWorker 共用 m_mutex 下做跨 Worker 同名检查
- 插件重启风暴时上报频繁会拉长调度临界区

### M-5 SetAllowedEndpointHosts 数据竞争 API
- 写侧无锁：`PluginRegistrationV2Rpc.cpp:195-198`（std::vector 直接赋值）
- 读侧并发：同文件 :270、:288（brpc 工作线程）
- 当前仅 WorkerApp.cpp:166→187 启动前调用一次，属隐含约定

## 二、基础设施问题定位

### I-1 endpoint 校验双实现
- common 版（不支持 DNS/CIDR）：`src/common/Net/Endpoint.cpp`
- worker 版 150 行匿名空间（支持 IPv6 括号/DNS/CIDR）：`PluginRegistrationV2Rpc.cpp:22-169`

### I-2 常量双轨与死码
- 死常量：PluginConstants.h:37-53 的 kMaxPlugin*、kPluginError* 系列（零引用）；kDefaultPluginTimeoutMs/kPluginConnectTimeoutMs/kDefaultWorkerHealthProbeIntervalMs 零引用
- 实际硬编码处：PluginClient.h:27-29（connect=3s/rpc=120s/probe=3s）
- 重复定义：PluginConstants.h:50 kPluginRegistrationRpcTimeoutMs vs RegistrationSession.cpp:21 匿名空间同值
- ProtocolValidation.cpp:14 自定 kMaxRouteKeyLength 与 kMaxRouteKeyBytes 双份

### I-3 结果大小双轨
- PluginRuntimeOptions.maxResultBytes 默认 64MB（PluginRuntime.h:24），两 App 均未传通（H-6 重构后基类 BuildRuntimeLocked 也未设置——保持原行为）
- HostExecutor 按 MaxResultSizeMb() 默认 32MB 内部自查（HostExecutor.cpp:367-371）
- ModelExecutor 包内 max_result_bytes 执行期自查（ModelExecutor.cpp:474）

### I-4 HostExecutor YAML 错误处理不一致
- 静默吞：default_timeout_ms / max_result_size_mb（HostExecutor.cpp:124-135 空 catch）
- 不捕获直接逃逸：max_concurrency / max_queue_depth / max_payload_bytes（136-144 无 try）
- 参照正例：ModelExecutor.cpp:213-227 readPositiveSize 统一报错

### I-5 ExecutionContext 字段不可信
- algorithm 永远取第一个：HostExecutor.cpp:345
- requestId = "exec-" + 指针地址：HostExecutor.cpp:344

### I-6 健康检查死接口
- `IPlugin::IsHealthy`（IPlugin.h:149）、`PluginExecutor::Healthy`（PluginExecutor.h:22）：运行时链路零调用
- 仅 HostExecutor.cpp:384-397 实现；ModelExecutor::Healthy 直接 return true（498-502）

### I-7 common 目标 include 路径拼凑
- dcp_log/dcp_identity/dcp_net/dcp_config 均 `PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}`（src/common/CMakeLists.txt:89,113,122,129）暴露整个 src/common
- 受影响用法示例：WorkerApp.cpp:24-26 的 "Identity/Uuid.h"、"Log/Log.h" 裸二级路径

### I-8 CLI 三风格并存
- gflags：ModelHostMain.cpp:43-51
- 手写：PluginHostMain.cpp:32-91（不支持 --flag value 分离形式）
- ParseConfigPath：三个主进程 main
- standalone 配置段重复：config/dcp.yaml:5-20 与 master/worker 段字段数值重复，StandaloneApp 只读 standalone.*（StandaloneConfig.cpp:32-36）
- 注：H-6 已将 /opt/dcp/conf 回退收敛为 ResolvePluginHostConfigPath（I-8 子项部分完成）

## 三、工程化与测试

### E 系列
- E-1 CI：`.github/workflows/ci.yml` on.push.branches=[main]；lint find 表达式缺括号只查 .h
- E-2 `.gitignore` 含 `/conan/` 但 conan/profiles、conan/recipes/brpc 已被跟踪（规则前加入）——新增文件会被静默忽略
- E-3 e2e 固定端口：test_http_e2e.sh:12-19（18710-18726）、test_multi_worker_e2e.sh:16-22（18730-18736）；对照正例 test_standalone_e2e.sh:102-111 find_free_port
- E-4 固定 /tmp db：JobServiceTest.cpp:58、MasterHttpServiceTest.cpp:580,608,638,674,700,811；参照正例 MasterControlV2RpcTest.cpp:53（pid 后缀）

### T 系列盲区
- T-1 src/common/Log 零测试（LogConfig.cpp 解析逻辑）
- T-2 StandaloneApp 启动顺序/回滚仅 e2e 黑盒；白盒注入钩子 failAfterMasterStart 已存在（StandaloneApp.cpp:71-74）可直接复用
- T-3 worker 无 integration 层（test/worker 仅 unit+fixtures）；真实注册链由 ModelHostWorkerRegistrationTest 覆盖
- T-4 bellhop 测试手工 add_executable/add_test 绕过 dcp_add_gtest（test/algorithm/bellhop/CMakeLists.txt），且硬编码 -fno-tree-ter workaround

## 四、H-1～H-7 过程中的经验教训（防重复踩坑）

0. **E-1b 为假阳性**（P1 实测发现）：审查报告称 CI 的 `find -name "*.cpp" -o -name "*.h"` 缺括号导致只检查 .h——实测 GNU find 在无显式 action 时对整个表达式统一 `-print`（两种写法均输出 148 个文件），原 CI 写法在 Linux 下行为正确。已保留显式括号作为防御性明确化。教训：**"模式推断型"发现必须实测验证后再写入提交说明**。
1. 北向 HTTP 合同的 status 是大写枚举（SUCCESS/FAILED/PENDING/RUNNING），权威在 HttpGateway::InternalJobStateToString（HttpGateway.cpp:151-165）——写系统级断言前先查合同
2. C++ 块注释内不能出现 `/*` 字符序列（如 lib/*.so 会挂 -Wcomment=-Werror）
3. 测试源文件若直接 #include <sqlite3.h> 建 fixture，CMake 目标必须显式链接 SQLite::SQLite3（库 PRIVATE 传递不提供头文件搜索路径）
4. cpp-httplib 0.47 ThreadPool(n, max_n, mqr) 支持 new_task_queue 自定义；读写超时不约束 handler 执行时长
5. bthread 协作式调度前提是阻塞点为 bthread 原语；httplib 同步 IO 无法与之结合（详见 docs/northbound-concurrency-evolution.md §3）
