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

## 五、第二轮全库审查新发现（2026-08-29）

> 编号：F-*=Master、W-*=Worker、N-*=common/plugins/standalone、B-*=构建/测试/CI。
> 高优先级六项已于 2026-08-29 修复（提交见 task_plan.md 对应小节），其余为中低优先级遗留。

### Master（F 系列）

- **F-1【高·已修】** RuntimeDb 无 WAL + busy_timeout=100ms + 一次 BUSY 永久降级（RuntimeDb.cpp:146,375）
- F-2【中】 ReserveWorker/ResolveModel 每请求全局锁内 O(W×P) 全表扫描+排序（WorkerService.cpp:182-243,289-315）；M-4 决策未覆盖调度热路径
- F-3【中】 Job↔Worker 类型层循环依赖：JobTypes.h:15 include WorkerTypes.h，WorkerClient.h:16 include JobTypes.h；执行端口契约无归属层
- F-4【中】 bthread 周期清扫样板三处重复且 notify 纪律分叉（JobService.cpp:150-217 锁内 vs WorkerService.cpp:64-68 锁外）
- F-5【中】 异步提交同一 payload JSON 解析 3 次（HttpGateway.cpp:254 → JobService.cpp:72 → :114）
- F-6【中】 (endpoint, instanceId) 身份二元组 Data Clump + instanceId/workerInstanceId 双命名（WorkerTypes.h:26-37 vs :52-57）
- F-7【中】 JobService::Calculate 不受 m_accepting 闸门控制，与 StartJob/Stop 合同不一致（JobService.cpp:98-110）
- F-8【低】 JobExecutionPort 回调捕获裸指针，正确性仅靠 ResetLocked reset 顺序（MasterApp.cpp:42-49,189-194）
- F-9【低】 文档称处理 SIGINT，实际所有 main 仅注册 SIGTERM（MasterApp.h:112,149 vs MasterMain.cpp:45）
- F-10【低】 dcp_master_core 将 SQLite::SQLite3/dcp::config 置 PUBLIC 链接，无头文件暴露需要（src/master/CMakeLists.txt:25-40）
- F-11【低】 RuntimeDb Prepare→bind→step→WARN→Rollback→Mark 样板重复 8+ 次；ProjectPlugins 循环内重复 Prepare（RuntimeDb.cpp:195-274）
- F-12【低】 未使用 include：WorkerTypes.h:12,16、WorkerService.h:17,21、MasterMain.cpp:11
- F-13【低】 HandleQueryJob 对"合法 JSON 但非 object"误报"不是有效 JSON"（HttpGateway.cpp:487-489）
- F-14【低】 MasterControlV2Rpc::RegisterWorker accepted=false 分支不可达（MasterControlV2Rpc.cpp:114-118）

### Worker（W 系列）

- **W-1【高·已修】** 插件计算超时当传输失败摘除健康实例（PluginClient.cpp:95 + PluginService.cpp:102）
- **W-2【高·已修】** MasterSession 失败路径退避失效→重试风暴（MasterSession.cpp:226-233,195-223）
- W-3【中】 MasterSession::Stop 与 Start 并发：Start 置 kRunning 前不复查 phase（MasterSession.cpp:71-76 vs :91-93）
- W-4【中】 SelectInstance 每次计算在目录唯一锁内 O(N) 全表扫描+BuildRouteKey 字符串构造+排序（PluginDirectory.cpp:150-176）
- W-5【中】 bthread_start_background 失败分支不释放 m_startGuard，会话永久报废（MasterSession.cpp:76-81）
- W-6【中】 RegisterPlugin 持 m_registrationMutex 同步执行 removedCallback/NotifyPluginsChanged，隐式锁序（PluginRegistrationV2Rpc.cpp:103-115 → PluginService.cpp:82-92 → MasterSession.cpp:122-131）
- W-7【低】 PluginChannelPoolOptions 字面量默认值与 PluginConstants.h:30-31 重复（WorkerApp.h:62-64）
- W-8【低】 启动日志对已含端口地址再拼 ":%s"，输出 master=ip:port:ip:port（WorkerMain.cpp:43-44）
- W-9【低】 PluginDirectory.h:21 同目录 include 带前缀，违反 AGENTS 规范
- W-10【低】 WorkerApp 停机路径两处注释描述的约束实际不存在（WorkerApp.cpp:312-313,352；removedCallback 是空 lambda）
- W-11【低】 PluginService::SelectInstance 无生产调用方；GetState/PluginCount 仅测试使用（PluginService.h:56,60-61）
- W-12【低】 插件注册身份校验 Adapter 与 Directory 双重重复（PluginRegistrationV2Rpc.cpp:163 vs PluginDirectory.cpp:25-27）
- W-13【低】 WorkerApp 静默覆盖 masterSession.workerInstanceId 配置（WorkerApp.cpp:201）

### 基础设施（N 系列）

- **N-1【高·已修】** 插件执行无框架侧超时，挂死插件永久占满并发槽（PluginRuntime.cpp:74）
- **N-2【高·已修】** IPlugin 库路径无包含性校验，与 ModelExecutor 防线不对等（HostExecutor.cpp:193-197）
- N-3【中】 I-3 结果上限双轨在 ModelHost 侧残留：ModelHostApp 未设 loaded->maxResultBytes，ModelExecutor 无 MaxResultBytes 访问器（ModelHostApp.cpp:32-36）
- N-4【中】 ModelHost `--http` flag 名不副实：宣称 HTTP 实际起 baidu_std（ModelHostMain.cpp:14,49,256）
- N-5【低】 default_timeout_ms 是 I-4 显式报错整改的漏网字段：:166 校验条件未包含（HostExecutor.cpp:126-133,166）
- N-6【低】 metadataDigest/normalizedModelInfo 只写死码，连带 OpenSSL::Crypto 链接冗余（ModelExecutor.cpp:39,46-48,130-142,229-230；Model/CMakeLists.txt:29）
- N-7【低】 ToProtoType switch 双份（PluginRegistrationClientV2.cpp:30-39 与 PluginRuntimeV2Adapter.cpp:17-26）
- N-8【低】 版本规范化与字段抽取逻辑三处重复（ModelHostMain.cpp:86-128 vs ModelExecutor.cpp:83-100,168-177,385-388）
- N-9【低】 LogConfig.cpp:9-10 include 顺序违规（AGENTS 唯一硬违）
- N-10【低】 IPlugin.h:12 guard 为 DCP_COMMON_PLUGIN_IPLUGIN_H 与实际位置 src/plugins 不符
- N-11【低】 plugins/demo_model/include/demo_interface.h:9 用 #pragma once 违反统一 guard 规范
- N-12【低】 PluginRuntime 超限载荷先 parse 后拒绝（原 :51-53；N-1 重写时已顺带修复）
- N-13【低】 StandaloneMain.cpp:37-43 SIGTERM 注册在 app.Start() 之后，启动期收到信号裸死（对照 PluginHostMain.cpp:191/ModelHostMain.cpp:349）
- N-14【低】 HostExecutor algorithms 全空串清单通过加载校验，运行期才报错（HostExecutor.cpp:112-123,362-364）

### 构建与 CI（B 系列）

- **B-1【高·已修】** CI 缺 conan profile detect，新 runner 必失败（ci.yml:41,66）
- **B-2【高·已修】** E-1a 声称完成实际未落地：65b4b2f 仅改 find 括号，branches 仍 [main]（整改记录与事实不符，教训：CI 类整改需以文件现状为准复核）
- B-3【中】 依赖方向守卫脚本 FORBIDDEN 目标名不存在（dcp_plugin_core 等全仓零匹配），四条规则三条空转且未接入 CI（check-target-dependencies.py:9-14）
- B-4【中】 CI 零缓存：三路构建每次全量装 13 依赖，无 conan home 缓存/ccache（ci.yml 全文件）
- B-5【中】 测试无默认 TIMEOUT、job 无 timeout-minutes：挂死可阻塞 CI 达 6 小时（test/CMakeLists.txt:109-121 仅 3 个测试显式设置）
- B-6【中】 brpc recipe 双轨：Docker 离线链用自建 recipe，build.sh/CI 直接解析 ConanCenter 同版本，无对齐校验（conan/recipes/brpc vs scripts/build.sh）
- B-7【低】 测试直接编译生产源文件，链接清单手工维护与生产可执行漂移（test/plugins/CMakeLists.txt:17-18,30-31,68-69,82-83）
- B-8【低】 三个可执行目标重复链接 core 已 PUBLIC 传播的依赖（src/master/CMakeLists.txt:51-57 等；dcp::log 显式链接是必要的保留）
- B-9【低】 PROTOBUF_IMPORT_DIRS 死变量（src/CMakeLists.txt:6）
- B-10【低】 test_http_e2e.sh:89-96 端口显式覆盖语义破损：read 整体覆盖全部变量，显式传入的端口从不生效
- B-11【低】 package.sh 死码 tmpfile2、失效的 VERSION 空串回退（scripts/build/package.sh:102,128,469-470）
- B-12【低】 coverage job 手工复刻构建配置已与 build.sh 漂移（ci.yml:64-72）
- B-13【低】 lint job clang-format 未固定版本且 apt-get install 前无 update；banned-patterns 不覆盖 test/（ci.yml:23-24）
- B-14【低】 e2e 脚本测试挂在 if(GTest_FOUND) 内，gtest 缺失时静默消失（test/CMakeLists.txt:107,123-141）
