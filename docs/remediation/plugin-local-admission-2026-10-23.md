# 插件自主并发准入整改实施记录

## 目标、范围与验收

插件每个运行时代次以冻结的 `max_running` 独立控制计算活动；初始执行与子调用恢复共用本地额度。
Platform 保留一次执行授权、在途会话信用、任务绑定及 Returned/Drained 跟踪，删除活动许可账本。
公共及内部 RPC 同步升级 v14；HTTP v4、BTL1、Model ABI、数据库格式不变。
保留已有声学命名、默认并发 8、自动分块、H/M 改动；不涉及部署管理、目录迁移、提交或发布。

阶段及依赖：先验证本地门禁和真实尾部；再同批切换宿主、Platform、v14 和消费者；最后集成、
Sanitizer、格式、静态分析及目标依赖验证。中间状态不部署。
验收覆盖本地容量、双插件合计 16、子调用释放/恢复、取消/超时/停止的真实退出、无活动 RPC、
旧版本接入拒绝、领取响应丢失不重复执行、HTTP 三拓扑与临时安装。

风险：恢复与初始启动竞争同一门禁；逻辑回包先于真实尾部；协议破坏性升级须全套停机切换，
旧任务不重放，回退须整套进行。不得使用旧验证记录充当本轮证据。

## 实施与验证

- 起点：`df4797bda903c9cbdac0642300820efd22632d49`；已有 36 个修改文件，差异备份于
  `build/verification/plugin-local-admission/baseline.diff`，不覆盖已有改动。
- 已完成：正式声学/Model 宿主统一使用本地 RuntimeActivity；初始执行及恢复共用冻结容量，注入不一致拒绝。
- 原生业务队列不逐项创建等待线程；本地额度延续至请求预算和完成捕获析构。移除远程启动线程、票号和重试。
  终止清理额度也保留至相同捕获尾部结束，最终专项 `runtime-tail-final.log` 4/4、`asan-tail-tests.log` 4/4 通过。
- RuntimeActivity 和子回复集合改用标准库同步；等待只发生在原生业务线程，通信回调只做短临界区更新。
  仍保留既有 butil UTF-8 边界工具依赖，不扩大重构。
- Platform 删除节点活动上限、实例活动账本及三个 RPC；保留 Claim、绑定/投递确认、取消和 Returned/Drained。
  Job 预取独立固定为 8；HTTP 删除两个活动指标，不用其他计数替代。
- 用户追加要求已落实：`cmake/DcpRpcVersion.cmake` 唯一定义版本，九份 `.proto.in`、稳定命名空间别名和
  构建元数据共用。内部文件/目标不带版本后缀，线上 package/service 仍带版本；旧登记调用在进入处理前失败。
- 现行架构、参考、模块 README 与 AGENTS 入口已同步；数据库格式、HTTP v4、BTL1 和 Model ABI 不变。

## 行为证据

- 正式 PlatformApp + 两个 PluginHostApp，通过执行闸门同时保持 16 个算法，每个峰值 8；第九任务等待并成功。
  输入/结果传输按既有并发边界逐项准备和回传，未放宽生产传输额度。
- 同插件容量 1、跨插件、多父任务恢复、停止时恢复排队及独立清理闸门均通过。
- 新增请求捕获析构阻塞回归，证明逻辑完成后仍持有本地槽；既有非协作算法、超时回包、回调重入、异常、
  队列/输入/内存容量和部分启动/重复 Stop 回归保留。
- descriptor 证明没有活动 RPC；领取响应丢失只查询同一任务。注入 v13 登记服务名，当前登记处理计数为零。
- 版本生成回归在临时副本中仅改一处版本，九份合同的 package/引用及 C++ 别名全部同步；重复模板登记明确失败。

## 实际验证与失败处理

日志均在 `build/verification/plugin-local-admission/`，本记录只使用本轮执行证据。

1. `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release`：成功（`final-build.log`）；后续专项按当前源码增量构建。
2. `python3 scripts/run_tests.py release -- --parallel 1 --no-tests=error`：完整选择 122 项，最终全量运行 118 通过、
   4 项失败（`release-final3.log`）。三项为模板迁移后的夹具/文件清单未同步，已修复；另一项定位为下述执行事实竞争。
   `final-recheck.log` 的协议生成、目标守卫、静态目录/版本生成、测试入口及结果流程 5/5 通过；最后业务修复另见第 3 项。
3. `python3 scripts/run_tests.py release --regex '^dcp_platform_(task_node_execution_client|execution_outcome_flow|task_delivery|application_combined_lifecycle)_test$' -- --parallel 1 --no-tests=error`：4/4 通过
   （`continuation-fix-tests.log`）。已完整接收的 Timeout/ExecutionFailed 原有 MayContinue 不再由父 Drained 改写，
   新确定性用例断言原诊断、外部码和执行事实保留，查询数为零；真实不确定发布仍查询原任务，不重发。
4. 最后以真实 cgroup 运行统一执行闸门及声学 HTTP combined/control-execution/multi-node：4/4 通过
   （`http-final.log`）。全量运行中真实 Model 进程 9.42 秒、临时组件安装 123.19 秒通过。
5. ASan/UBSan：Runtime、子调用、统一宿主、Model、声学原核/池/执行器 8/8（`asan-accepted-tests.log`），
   最后新增的节点客户端和错误传播 2/2（`asan-continuation-tests.log`）。保持 detect_leaks/ halt_on_error，
   仅使用现有 `test/sanitizers/BrpcLeak.supp`，没有新增抑制。
6. TSan：本地 ExecutionRuntime 与 ChildCalls 2/2（`tsan-accepted-tests.log`），包含捕获尾部、恢复和清理通道。
   Conan 第三方依赖未重新插桩，此结果不代表完整 brpc 网络栈经过 TSan 验证。
7. LLVM 18 格式检查覆盖 110 个已修改手写文件，静态分析首轮 8 个 TU 及最终相关 TU，实际目标依赖守卫通过；
   精确最终日志见 `format-final.log`、`tidy.log`、`tidy-final.log`、`dependencies-final.log`。

失败与修正保留：

- 早期双插件同时收发触发既有传输容量拒绝；改为用闸门证明计算重叠并有序收发，不改变生产资源额度。
- 首次隔离网络全量运行保留了用户命名空间 capabilities，导致两项 chmod 故障注入失效；最终运行在启动 loopback 后
  用 setpriv 清空全部 capabilities，EUID 保持 1000，两项均通过，没有修改权限测试期望。
- 初始 TSan 无法观察未插桩 bthread 锁；本地门禁及原生等待的子回复集合改用标准库锁后 2/2 通过，未添加抑制。
- 协议集中化期间独立 CMake 夹具路径、模板清单、C++17 string_view 拼接及非模板生成的目录作用域检查均已修复。
- 核对纯执行目标依赖时确认 ExecutorResultPolicy 仍使用 butil UTF-8 工具，因此保留原 brpc 私有依赖；
  不把取消 bthread 锁误当成已消除全部工具依赖。实际依赖扫描曾报告两个声学消费者对象的 Ninja 依赖过期，
  专项重编译后守卫通过（`dependency-consumer-build.log`、`dependencies-final.log`）。
- 全量错误传播曾出现一次 MayContinue 被抹去；单项 30 次、完整错误流程 30 轮未复现。源码审查最终定位
  ConfirmFailedPublication 会对明确业务错误查询并用父 Drained 改写事实，已修复并补充确定性回归。
- 自动审批拒绝广泛字符串改写/整体测试覆盖；后续使用明确逐文件补丁，分模块编译和回归，无未完成权限阻塞。

## 交付边界

本轮无剩余实现事项，未提交、部署或发布。升级/回退须 Platform 与全部插件整套停机切换，旧任务不重放。
现有配置及数据保留，内存/输入/队列/结果/发布额度不足继续明确报错；不扩展远程独立部署和目录布局。
