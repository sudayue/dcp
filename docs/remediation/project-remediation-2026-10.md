# DCP 全项目剩余问题整改计划与执行记录

编制日期：2026-10-04；完成日期：2026-10-05。起点：`cd012d24c3223d891ed22aa1ffc6682af138faf8`（VERSION 2.2.0）。
依据：2026-10-04 逐项核对结果。原 41 项中 A01/A02/AO03 已关闭，本计划覆盖 **37 项未解决及 AO05 部分完成，共 38 项**。

## 目标与非目标

逐项修复已确认缺陷，完成有明确收益/合同的优化，固化失败回归并更新现行架构、接口和交付说明。保留 C++17、core/runtime/rpc/app 分层、独立 Plugin Process、精确发布选择、单向运维投影及禁止透明计算重试的合同。

不修改用户未跟踪 data/ 和离线缓存；不部署、发布、推送；代码提交仅按用户明确授权执行；不恢复旧 Host/ABI，不重新录制参考值掩盖数值回归，不扩大物理能力声明。新增行为或失败分类逐条记录，公共 SDK ABI 和冻结 v1 正常帧保持兼容。

## 阶段、依赖与验证

按表顺序执行；每阶段同步实现、调用者、必要回归与现行文档，本地实现和合同验收后进入下一阶段；外部环境验证可继续后台执行，但相关项保留未关闭，最终验收前必须明确结果。阶段内跨层改动整体验证，不只修改声明。

| 阶段 | 问题 | 目标 | 涉及模块 | 验收 | 状态 |
|---|---|---|---|---|---|
| S1 | A09 | Codec 解码前资源限制 | common/Protocol/Acoustic、Codec 消费者 | 冻结 v1 帧不变；畸形重复字段/文本/未知字段在 protobuf 分配前失败；Codec、执行器、SDK 回归和分配探针 | 已验收 |
| S2 | B01, B02, B03, B09 | 一致的构建、容器与测试入口 | Conan、构建脚本、Docker、CTest | 统一本地 recipe 准备；VERSION 为唯一版本源；测试依赖缺失失败；容器消费正式安装清单及当前实例配置 | 已验收 |
| S3 | A03, A04, A05, A06, A07, A08, AO01, AO02, AO04, AO05 | 数值输入、环境读取与支持合同 | 声学/环境模块、SDK、Codec | 边界输入拒绝；正确地理覆盖与缺测/维度识别；非有限数值明确失败；共享物理支持矩阵；数学性质与 1/2/4/8 线程误差；锁缩小及重复读取优化测量 | 已验收 |
| S4 | W01, W02, W03, W04, W05, W06 | 插件运行生命周期、容量与首次调度 | PluginRuntime、Worker、Model | 阻塞回调不释放真实槽、不阻塞监控；端到端广告容量一致；Model JSON 合同；删除与创建通道交错收敛；异构实例首次选择不透明重试 | 已验收 |
| S5 | M01, M02, M03, M04, M05, M06, M07, M08, M09, M10, M11, M12 | Master 状态、资源、期限与投影 | Master、Worker 报告、共享控制协议、HTTP | FD 准入；报告源序号；可重试单向投影；公共头消费者；真实 ready；启动失败回滚；入口总预算；慢盘下状态/期限；组件 RAII；窄目录查询 | 已验收 |
| S6 | B04, B05, B06, B07, B08 | 安装事务、启停政策与入口文档 | 部署脚本、systemd、现行 README | 不删除碰撞用户文件；安装/启停共锁；多组件共享资产事务；停止期限和强制退出政策；逐条 CLI/产物合同 | 已验收 |
| S7 | 全部 | 最终一致性审查与验收 | 全项目 | Debug/Release 全量测试、格式/架构门禁和受影响 tidy；内存/并发专项；实际可执行的交付验证；明确外部环境边界 | 已验收 |

主要风险及处理：

- 严格数值检查可能拒绝原先错误成功的输入；保留合法数值基线，对新拒绝条件建立回归及文档。
- 报告序号需要同时修改协议、生产者与消费者；定义零值/旧节点兼容策略，并在同一同步边界拒绝旧快照。
- 完成回调、磁盘写入和数据库投影可能延后真实资源释放；逻辑终态与物理所有权分别验证，Stop 不在等待自身的回调内执行。
- 容器/冷缓存/systemd/aarch64 验收依赖环境；本地合同与可执行验证先完成，缺少外部条件时记录具体未覆盖项，不将源码检查冒充部署通过。
- 优化先确定合同和测量方法，不能只为缩短代码增加间接层；新缓存和队列有明确容量及停止策略。

## 逐项状态

“已验收”必须有当前实现的正式测试或指定探针证据；原全量通过不能替代新增失败条件。

| ID | 阶段 | 整改事项 | 状态 | 验收证据/剩余事项 |
|---|---|---|---|---|
| A09 | S1 | Codec 在数量验证前构造完整 protobuf | 已验收 | Debug Codec/执行器/SDK 3/3；Release Codec 1/1；正式 E2E/安装/四进程 3/3；畸形帧 RSS 13400 KiB，分配峰值回归 <64 KiB；s1-runs.json |
| B01 | S2 | Docker 消费旧目录和已删除 Host | 已验收 | 交付合同 9/9；冷 Conan 缓存恢复/依赖重建；正式 Standalone/插件镜像构建；身份登记与冻结 v1 计算成功、736 字节结果、两容器正常退出；基础 apt/pip 下载受网络超时限制 |
| B02 | S2 | Conan recipe 准备入口不一致 | 已验收 | 交付合同 9/9；冷 Conan 缓存恢复/依赖重建；正式 Standalone/插件镜像构建；身份登记与冻结 v1 计算成功、736 字节结果、两容器正常退出；基础 apt/pip 下载受网络超时限制 |
| B03 | S2 | 离线缓存从动态表达式提取版本 | 已验收 | 交付合同 9/9；冷 Conan 缓存恢复/依赖重建；正式 Standalone/插件镜像构建；身份登记与冻结 v1 计算成功、736 字节结果、两容器正常退出；基础 apt/pip 下载受网络超时限制 |
| B09 | S2 | 缺测试依赖时静默缩小集合 | 已验收 | 交付合同 9/9；冷 Conan 缓存恢复/依赖重建；正式 Standalone/插件镜像构建；身份登记与冻结 v1 计算成功、736 字节结果、两容器正常退出；基础 apt/pip 下载受网络超时限制 |
| A03 | S3 | float 量化后不变量失效 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| A04 | S3 | 极大有限方位角产生 NaN/整数转换 UB | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| A05 | S3 | GlobalFast 极区断面截短 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| A06 | S3 | NetCDF unsigned/64 位默认填充值漏识别 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| A07 | S3 | NetCDF 坐标维度缺少双射 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| A08 | S3 | 声源校验使用地形首值 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| AO01 | S3 | 数值失败被映射为正常 TL | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| AO02 | S3 | 跨层物理选项支持矩阵分散 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| AO04 | S3 | NetCDF 全局锁及重复列读取 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| AO05 | S3 | 独立数值性质与多线程误差口径 | 已验收 | Debug 13/13、Release 7/7；环境 TSan 11 用例；重复列读取 2→1；线程最大误差 0.0000153 dB；s3-debug-all.log/s3-release.log/s3-tsan-environment.log |
| W01 | S4 | 回调未结束便归还运行槽 | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| W02 | S4 | 阻塞回调暂停唯一 Monitor | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| W03 | S4 | Worker 接收容量与广告容量矛盾 | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| W04 | S4 | Model 成功结果未验证 JSON | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| W05 | S4 | 删除后延迟 Channel 创建重新入缓存 | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| W06 | S4 | 首次调度不考虑单实例真实占用 | 已验收 | Debug/Release 插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例；s4-debug-all.log/s4-release-all.log/s4-tsan-runtime-current.log |
| M01 | S5 | 结果 FD 未纳入准入预算 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M02 | S5 | 同实例报告缺少源序号 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M03 | S5 | 投影失败丢事件且不对账 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M04 | S5 | 同步投影阻塞控制/完成路径 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M05 | S5 | 公共头和 CMake 传播依赖不一致 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M06 | S5 | HTTP 状态不消费真实 ready | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M07 | S5 | HTTP 启动超时可能无限 join | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M08 | S5 | HTTP 准入前拷贝与内存预算 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M09 | S5 | Registry 锁内磁盘操作及旧时间采样 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M10 | S5 | Publishing 期间及时超时可见性 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M11 | S5 | WorkerService 生命周期与后台异常边界 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| M12 | S5 | 单发布准入构造全量目录 | 已验收 | Debug 34/34、Release 33/33+新消费者 1/1；最终变更两模式 8/8；ASan 5/5（detect_leaks=0）；s5-master-*.log/s5-final-*.log/s5-asan.log |
| B04 | S6 | 安装器删除未纳管 .pending | 已验收 | 安装合同 21/21、停止合同 12/12、开发入口 5/5；正式 Debug 五组件真实安装消费通过；s6-*-contracts.log/s7-full.log |
| B05 | S6 | 安装与启停锁不互斥 | 已验收 | 安装合同 21/21、停止合同 12/12、开发入口 5/5；正式 Debug 五组件真实安装消费通过；s6-*-contracts.log/s7-full.log |
| B06 | S6 | 现行入口残留旧说明 | 已验收 | 安装合同 21/21、停止合同 12/12、开发入口 5/5；正式 Debug 五组件真实安装消费通过；s6-*-contracts.log/s7-full.log |
| B07 | S6 | 共享资产协同升级事务 | 已验收 | 安装合同 21/21、停止合同 12/12、开发入口 5/5；正式 Debug 五组件真实安装消费通过；s6-*-contracts.log/s7-full.log |
| B08 | S6 | 部署停止期限和强制退出政策 | 已验收 | 安装合同 21/21、停止合同 12/12、开发入口 5/5；正式 Debug 五组件真实安装消费通过；s6-*-contracts.log/s7-full.log |

## 实际执行记录

### S0：计划与基线

- 工作区无已有跟踪修改；保留 3 个离线缓存归档及 data/。
- 基线复核已有：声学/环境定向 CTest 5/5、依赖门禁通过；数值/运行时/安装缺陷探针仍失败。
- 本计划是当前整改入口，旧代码整改和声学整改记录保持历史范围，不作为本计划已完成的证明。

### S1：Codec 解码前资源限制

- 已验收：不构造 protobuf 对象的线格式预检；跨 singular 分片累计数组/重复消息额度，限制文本、未知字段及解码工作额度。冻结正常 v1 帧保持一致。
- Debug Codec/执行器/SDK 3/3、Release Codec 1/1、正式 E2E/安装 SDK/四进程消费者 3/3 通过；改动文件格式通过。
- 原 1048582 字节畸形帧 RSS 13400 KiB（核对基线 59832 KiB），正式分配回归峰值 <65536 字节。命令、退出码与日志：build/verification/project-remediation-20261004/s1-runs.json。

### S2：一致构建与容器入口

- 已验收：统一 Conan 2.29.1/四个本地 recipes；VERSION 校验；缺少 Python/GTest 的配置失败；Docker 直接使用正式 CMake 安装组件及实例 YAML，调用者和现行 Docker 文档同步迁移。
- 新增交付合同 9/9 通过，包含两次隔离 CMake 缺依赖注入；日志 s2-delivery-contracts.log。
- 旧构建镜像下载 spdlog 遇到 GitHub 超时，已取消本任务的独立标签构建；保留日志 s2-docker-standalone.log。随后从现有完整 Conan 源码缓存建立离线构建基础镜像，已完成正式运行镜像验收。
- Conan 输入归档 .cache/source/dcp_source_cache_v2.2.0_amd64_release.tgz 已新建；用户原 2.1.0 归档、data/ 和 .offline-env/cache 三文件保持不变。

## 验证命令与剩余事项

每阶段使用 `./scripts/run_tests.sh debug --regex <受影响测试>` 与 `./scripts/verify.sh format <改动文件>`；协议/CMake/生命周期改动扩大消费者和集成。最终运行两模式全量及架构检查，按实际并发/内存风险选择 Sanitizer。执行日志保存在 build/verification，关键结果与未覆盖边界同步记入本文件和 docs/verification.md。

当前状态：38 项全部已验收，S1～S7 已完成。未覆盖的外部环境条件在 S7 和 docs/verification.md 中独立列明。

### S3：数值与环境合同

- 已验收 10 项：量化后不变量、地理有限角度/极区覆盖、全部数值类型默认缺测、坐标维度双射、range=0 水深、非有限数值错误、共享支持矩阵、锁缩小与重复列复用、独立性质/线程矩阵。
- 实际命令：`./scripts/run_tests.sh debug --suite acoustic --suite environment --xml` 13/13；`./scripts/run_tests.sh release --regex "acoustic_(contract|solver|section_codec|preparation|sdk_core|tl_executor)_test|environment_reader" --xml` 7/7；TSan 环境目标全部 11 用例通过。
- 18 组冻结夹具 × 1/2/4/8 线程，最大 TL 差异 0.0000153 dB（门限 0.01 dB）；同址相干阵列独立增益公式、五种插值恒定声速性质和原有 PCHIP 系数性质通过。修复常量 n²/二维列末位舍入，不重录夹具。
- GlobalFast 保留旧采样索引/标注前缀，并补齐距离覆盖；独立极区/多方位回归通过。重复栅格列实际 C API 读取次数从 2 次降为 1 次；同一 Reader 并发通过 TSan。
- 改动源码格式通过；日志 s3-debug-all.log、s3-release.log、s3-tsan-environment.log、s3-format.log，机器用例结果位于 test_reports/{debug,release}/。
- 未覆盖：aarch64 实机；ASan 与最终所有模块集成已由 S7 完成。线程容差只证明已登记模式，不构成全部物理环境的误差保证。

S2 容器验收补记：基础工具 apt/pip 下载超时，复用实际 Conan 2.29.1/CMake 4.3.4 工具层，在全新 CONAN_HOME 恢复源缓存并重建全部依赖成功。两个正式 Dockerfile 构建成功；镜像内实际摘要登记、localhost v3 RPC 计算冻结任务成功，结果 736 字节；插件和 Standalone SIGTERM 正常退出。仅隔离新标签/容器；基础工具网络初始化及 aarch64 实机仍未覆盖。命令脚本与日志：s2-docker-cold-cache.log、s2-docker-standalone-current.log、s2-docker-plugin-current.log、docker-smoke.py、s2-docker-smoke.log。

### S4：Worker 与 Plugin 生命周期

- 6 项已验收：回调尾部覆盖运行/队列容量；固定两个通知线程隔离监控；Worker 接收上限夹紧广告；Model 校验成功 JSON；缓存发布验证当前实例；按实际预留数量和异构执行槽分配，旧实例释放不影响新实例。
- Debug 与 Release 全部插件、Worker、Standalone 各 24/24；Runtime TSan 25 用例通过。Release 发现通知线程尾部尚未退出的执行器释放竞态，现已通过成功停止时 join 通知线程修复，失败停止仍保留请求资源至其实际结束。
- 单实例预留只计本 Worker 的在途调用；超时 RPC 返回后算法可能继续，PluginRuntime 仍保留实际执行槽，不能将预留视为远端算法已结束的证明。
- 日志 s4-debug-all.log、s4-release-all.log、s4-tsan-runtime-current.log；最终阶段扩大验证。

### S5：Master 状态、资源与投影

- 12 项已验收：保留结果不常驻 FD；同实例报告源序号；后台合并快照对账/重试与独立收敛指标；正确传播公共头使用要求；正式 ready；监听失败撤销；HTTP 流式头校验与全局预算；磁盘操作出表锁/同步后时间采样；Publishing 期限索引；WorkerService RAII/异常隔离；发布索引准入。
- Debug Master/Worker/Standalone 34/34；Release 33/33 与新消费者单独 1/1。最后指标与纯核心期限改动两模式定向 8/8。初次外部数据库锁注入与后台初始对账竞争，现将故障锁取得移到 Service 构造前，验证真实持锁条件而不靠调度时机。
- 低 FD 子进程 RLIMIT_NOFILE=128 下保存 512 个一字节结果并下载成功；阻塞 fstatvfs/unlinkat 不阻塞 Job 查询，阻塞 fsync 时及时显示 TimedOut，真实文件额度保留到写入结束。原始 TCP 只发一 MiB body 长度头而不发 body，缺失元数据仍立即收到 400。
- 锁故障下控制变更 <100ms；解锁后无需另一个报告即对账最新发布或移除。HTTP 两并发各 64 字节、共享预算 64 字节时第二个返回 503，回调尾部退出后恢复。
- Release 1000 Worker、1 候选、500 次准入：全量目录中位 335828 ns，索引 107 ns；checksum 同为 5500。此为本机微基准，不推导绝对吞吐。日志 s5-admission-list.log/s5-admission-index.log。
- ASan 5/5（detect_leaks=0）覆盖 Registry、结果存储、HTTP/宿主消费者和 WorkerService；最终调整后的 Sanitizer 与格式/静态分析已由 S7 完成，未覆盖 aarch64 实机。

### S6：安装事务、部署停止和现行入口

- 5 项已验收：随机独占暂存不碰用户 `.pending`；安装/卸载/导入/启停共用生命周期锁；批量组件统一文件/清单/静态登记事务；现行开发入口使用正式程序和显式配置；插件排空与部署停止期限可核对。
- 实际合同命令：`python3 test/scripts/test_package_install.py` 21/21；`python3 test/scripts/test_start_stop.py` 12/12；`python3 test/scripts/test_dev_entrypoints.py` 5/5，日志 s6-install-contracts.log、s6-stop-contracts.log、s6-dev-contracts.log。
- `./scripts/verify.sh full` 中 Debug 五组件正式重新打包、组合安装、Model 原格式导入、进程查询、SDK 计算和定向卸载通过，170.16 秒；没有复用旧包。此证据覆盖 S6 新工具的正式调用者。
- 部署策略：CLI 按插件 shutdown_timeout_ms 加 10 秒等待，可通过 --timeout 显式覆盖；期限到了仍只发送过 SIGTERM，保留活进程记录。插件自身期限到达可能由 HostProcessExitGuard 退出码 2 强制结束；systemd 模板保留 60 秒有限期限和最终 SIGKILL，前台启动检查排空加余量小于外层期限，长任务须同步调整 YAML 与服务 drop-in。
- 自动审批曾拒绝无限 systemd 停止等待方案，未执行该修改；有限期限方案已通过审批并验收。本任务未激活或修改系统服务。
- 原有开发启动脚本不再扫描或删除插件目录，只读取指定构建与 YAML，准备 runtime/logs、data、run；缺配置/缺构建/目录链接拒绝路径也已验证。

### S7：最终一致性验收

- 已验收：两模式正式构建及各 77/77 全量测试、两模式依赖隔离通过；最终 266 文件格式、147 个选定编译单元静态分析覆盖完整。首轮输入缓存/实际告警及修复后的验证顺序如下，不将失败的 full 入口计作通过。
- 当前源码两个容器已独立重建；冻结 v1 请求经正式 HTTP 和 v3 RPC 成功，736 字节结果；插件与 Standalone SIGTERM 退出码均为 0。命令及证据：docker-smoke-s7.py、s7-docker-{standalone,plugin,smoke}.log。
- ASan/UBSan 当前源码 12/12，通过泄漏检查（detect_leaks=1；仅沿用 BrpcLeak.supp 单一上游抑制）；TSan 当前环境、PluginRuntime、Master/Worker 核心 4/4，无新增抑制。构建及测试日志 s7-asan{,-build}.log、s7-tsan{,-build}.log；并发结论仅覆盖这些目标，不声称整个 brpc/bthread 链已被 TSan 检查。

S7 首轮完整入口在静态分析退出 1：两模式 77/77 与依赖门禁已通过；分析中补充头注释导致缓存长度不一致，另有 8 处具体可选值访问告警。保留 s7-full.log；冻结输入重验 s7-tidy-stable.log，冻结输入重验不再出现解析错误；实际 8 处访问告警分布于 6 文件，已用 emplace 返回的已建立值、单次查询及明确守卫处理，通知取出的同锁不变量仅作最窄规则说明。

- S7 最后修复验收：`./scripts/verify.sh tidy --mode debug` 对六文件及隔离 PCHIP 共 7 单元通过，s7-tidy-repair.log；其余已完成的稳定输入静态结果保持有效，全范围合计 147 个选定单元。最终 `./scripts/verify.sh format --all` 266 文件通过，s7-final-format.log。
- 两模式最后受影响回归各 9/9，s7-repair-debug.log、s7-repair-release.log；最后 TaskService 引用调整 ASan/UBSan/LSan 1/1，s7-asan-repair.log。纯通知规则说明不改变 Runtime 并发行为，已有 TSan 结果保持有效。
- 最后源码两个镜像重新构建/实际计算/停止全部通过，736 字节结果、两个退出码 0，无遗留测试容器；s7-docker-{standalone,plugin,smoke}-final.log。镜像为隔离整改标签，未发布或部署。
- 提示级诊断已评估并保留 301 条；数值分支、范围受控转换、返回约定及既有命名/复杂度不是新阻断缺陷，不通过重命名全仓或机械拆类清零。完整清单、选定范围、当前文件摘要和失败/成功序列：build/verification/project-remediation-20261004/final-summary.json。
- 未覆盖：aarch64 实机、systemd 服务实际激活、生产部署/发布；基础工具层全新网络初始化受下载超时限制。冷 Conan 源码缓存重建、当前容器计算和停止已实际通过。用户 data/ 与原离线归档保留。整改验收时尚未提交；随后按用户“分阶段commit代码更新”的授权拆分提交，未推送。

## 分阶段提交记录

2026-10-05 按用户授权在当前分支 `v1.0.0` 分阶段提交。各阶段同步实现、调用者、回归测试与现行模块文档；拆分仅改变 Git 暂存内容，已验收的代码和脚本文件指纹保持一致。

| 阶段 | 提交 | 内容 |
|---|---|---|
| S1 | `69b20ba` | 在协议解码前限制资源占用 |
| S2 | `01f898a` | 统一依赖准备与正式容器交付 |
| S3 | `ea5b116` | 统一数值输入与环境读取合同 |
| S4 | `6c10a43` | 修复插件回调占用与实例调度生命周期 |
| S5 | `6d51e8f` | 收敛任务资源期限与异步运维投影 |
| S6 | `cf92cac` | 支持组件协同升级并统一启停合同 |
| S7 | 本记录所在提交 | 汇总整改与最终验收记录 |

提交前逐阶段执行 `git diff --cached --check`，提交后核对文件指纹；提交操作未改变已验证实现，沿用上文实际验收结果，不将其表述为每个中间提交重新完成全量测试。用户数据、离线归档与忽略的构建/验收产物未纳入提交；未推送、部署或发布。

## 设计简化整改（2026-10-05）

本轮直接删除内部旧接口，保留公开 SDK ABI、HTTP/RPC、合法 YAML 默认值、Model ABI 和数据库 Schema。
目标为投影单路径、容量配置单来源、插件预留 RAII、SDK 槽位直接汇总及执行器状态收敛；不改变分层、
独立插件进程、实例隔离、完成权与停止排空合同。实施阶段未提交，随后按用户明确授权分阶段提交；
用户数据保持不变，未推送、部署或发布。

| 阶段 | 内容 | 状态 | 证据与剩余事项 |
|---|---|---|---|
| D0 | 冻结工作区与隔离成本基线 | 通过 | `before/` 保存实际工作区、HEAD、diff、文件摘要及安装消费者；最终快照为 `after-v4/`，生产产物沿用已核验的 `after-v3/`，不含用户数据 |
| D1 | Master 仅保留完整快照对账 | 阶段通过 | Debug Master 21/21；受影响 tidy 通过；d1-tests.log、d1-tidy.log |
| D2 | 配置单来源与明确失败 | 阶段通过 | Debug Master/Worker/Standalone 34/34；受影响 tidy 通过；d2-tests.log、d2-tidy.log |
| D3 | 单一选择与 PluginReservation | 正确性通过 | Debug Worker/Standalone 13/13；覆盖移动、旧实例、内联/异步尾部；ASan/UBSan/LSan 6/6，全量静态检查通过 |
| D4 | SDK 槽位直接汇总 | 阶段通过 | Debug acoustic/worker/standalone 25/25，SDK core 单项复验通过；d4-tests-final.log、d4-core-final.log |
| D5 | Model 状态及现行文档 | 阶段通过 | Debug plugin 11/11；元数据断言迁移到包解析；d5-tests.log |
| D6 | 完整质量与成本矩阵 | 质量通过、成本未验收 | 完整质量入口退出 0；Debug/Release 各 77/77；四项完整矩阵 5760 条、补充矩阵两次各 378 条、退化复核 828 条完成；SDK 进程新增峰值尚未完整归因 |

按 D0—D6 顺序实施，阶段内同步调用者、测试与现行说明。旧 S1—S7 证据不替代本轮验收。
数值或容量分类差异、释放余额非零、非正常退出、可复现超过 3% 的退化阻止验收；成本采样与
构建/测试分时执行，失败记录保留。两轮稳定改善至少 3% 才宣称提速。

### 内部接口与测试迁移

- D1：删除三种增量投影接口及公开中间行类型，仅保留 `ReconcileWorkers`；目录注册返回
  `directoryChanged`，报告直接返回业务结果，移除与过期只返回会话身份。数据库测试改用完整快照，
  源报告序号检查留在目录入口，数据库锁故障仍验证控制调用快速返回及最新状态收敛。
- D2：删除 `WorkerApp::Options::taskService`，任务准入和广告容量统一来自 `maxConcurrency`；
  `MasterSessionPolicy` 仅包含心跳周期与 RPC 超时。YAML 与应用构造复用数值规则，独立模块构造
  拒绝无效数值，保留直接构造应用的 endpoint 在 `Start()` 失败合同。
- D3：删除旧选择接口及手工 `ReleaseTarget`；runtime 的 `PluginReservation` 移动交付并精确释放
  原实例。`Call` 先销毁完成函数捕获，再释放插件预留，最后归还 Worker Permit；测试覆盖移动、
  异常、重复完成、发起尾部、异步完成、实例替换和停止交错。所有生产调用者及跨模块测试已迁移。
- D4：内部 `AssembleResults` 消费已接收固定槽位，`Finish()` 直接移动槽位；删除中间容器、第二次
  归位和单结果重复校验，保留完整性及双源关系检查。重复和关联篡改由接收测试验证，畸形结构由
  Codec 测试验证；安装头不变。
- D5：删除 ModelExecutor 六个无生产消费者的 getter，状态仅保留执行上限与动态库所有者；元数据
  断言迁到 ModelPackage 解析测试。CONTEXT、各模块 README、架构和参考文档同步更新。

### 本轮实际质量证据

证据根目录为 `build/verification/design-simplification-20261005/`，以下均为本轮实际执行：

- `./scripts/verify.sh full` 最终退出 0，日志 `full-verification-pass.log`：Debug/Release 正式构建及
  各 77/77 全量测试、两模式依赖隔离、全量手写文件格式与 Debug 静态分析通过，含隔离 PCHIP 诊断。
- 最初完整构建发现一个 Master 跨模块测试仍用旧选择接口，已迁移；随后全量分析发现 Catalog 测试
  一处 optional 访问守卫，修复后格式与定向 tidy 通过，再重新完成完整入口。前次失败日志仍保留，
  不计为通过；提示级诊断不等于阻断错误，未通过机械拆分或全仓重命名清零。
- 既有 `build/asan` 的相关六个目标编译后执行 CTest，ASan/UBSan/LSan 6/6，日志
  `asan-build.log`、`asan-tests.log`。启用 `detect_leaks=1:halt_on_error=1`，仅沿用
  `test/sanitizers/BrpcLeak.supp` 单一上游泄漏抑制，没有新增抑制。
- 成本工具合同 12/12：正常对照、矩阵变化、缺失/重复/额外样本、错误预热标记、数值篡改、异常退出、
  采样污染、CPU 超限及进程身份变化；`tool-contract-results.json`。最终使用本轮完整计时报告作夹具，
  不依赖旧报告；采样等待合同 10/10、产物复用门禁 2/2，均在采样结束后复验通过。

### 成本采样与采样工具诊断

- `formal-run-01` 的 Solve 计时、分配计量、默认容量均完成原定两轮 48 组合，分别为
  1728、1728、576 条记录。前后数值摘要一致；分配完整、释放余额为零，分组合的分配次数中位数
  与 payload 峰值均一致；默认容量每版本每轮均为 46 成功、2 拒绝。
- 首次 SDK 采样保留 717 条记录，随后大网格 ACT 组合发生容量拒绝，未计为通过。
  `sdk-capacity-diagnosis-02` 复现：63 份保留结果占用 1,058,550,079 字节，1 GiB 总额度只剩
  15,191,745 字节，不足以接纳下一份约 16 MiB 结果。两版本重复计算速度不同，使保留期内累计结果
  有差异；这是采样历史造成的结果存储额度耗尽，未修改产品代码或扩大任何额度。
- 驱动改为在每组交错样本前共同等待两版本正式过期回收释放空间，等待位于计算与响应计时之外，
  原输入、预算、60 秒保留期、默认 1 GiB 结果存储容量均保持不变；不自动重试失败请求、不丢弃慢样本。
  采样等待合同 10/10；原故障组合两轮 36/36 通过，最长等待约 17.7 秒，全部组件正常退出。
- `formal-run-02` 明确记录三项有效矩阵的来源和报告摘要，重新核对相同源码、产物、编译参数与输入，
  只重跑受影响的完整 SDK 48 组合；前次失败记录和原驱动保留，不以诊断子集替代完整矩阵。
  最终 SDK 两轮 1728/1728，数值摘要一致，864 个组件进程全部正常退出且未强杀；背景门禁无污染。

### 最终补充测量、复核与验收边界

- 正式路由性能消费者补齐必需的 `instanceName`，定向格式、编译、Debug tidy 通过；`after-v4/`
  保存修复后实际工作区。唯一非文档变化为该消费者输入，生产源码逐文件一致，编译条件及产物
  摘要与 `after-v3/` 主矩阵一致。复用记录、正式目标编译/链接命令和消费者摘要保留，不修改旧快照。
- 首次补充分配计量在 4096 描述上 `complete=false`，已拒绝：原固定表 32768 槽不足。
  补充探针统一使用 131072 槽，原 Solve 计量器未改。随后 runtime 探针的展示名称缺漏被修复，
  失败的 `supplemental-run-01/02` 保留；修复后全部组合重新执行。
- `supplemental-run-03/04` 各 378 条完整记录：报告 1/64/4096 描述、两版 core Reserve/Release、
  最终 runtime RAII Reserve/析构释放；两轮各预热 2 次、实测 7 次，无背景污染、分配完整且余额零。
  最大集合报告分配次数 56444→45154，payload 峰值 6272026→4544130 字节，分别减少约 20.0%/27.5%，
  两次完整补充矩阵一致。控制调用、真实 writer 接受报告、SQLite 事务和收敛等待分列。
- 全矩阵标记 13 个 Solve、8 个 SDK 时间退化候选；`regression-run-01` 独立复现 468+288 条。
  两个配对结果仍偏负的 SDK 用例由 `regression-run-02` 再复核 72 条。没有出现两轮中位数均超过 3%
  且配对同向的持续退化；追加复核也未保持原负向变化。所有样本保留，未丢慢样本、降规模、改预算
  或重录数值参考。Solve 两版探针二进制完全相同，其计时变化不能归因为本轮实现收益。
- **D6 成本仍未验收**：SDK 各进程 VmHWM 存在显著新增峰值。例如大网格 Single、窗口1、单实例的
  Worker 原矩阵两轮增加 152180/109976 KiB，同组合独立复现改为下降 230488/50096 KiB；这说明
  部分峰值没有稳定复现，但不能完整解释所有新增峰值。按方案保留该剩余项，不仅凭部分反向复现通过。
  后续须逐组合进行 live 分配和资源留存归因；若确认实现回归，修复、冻结新身份并重跑受影响完整矩阵。
- 逐组合时间、分配、容量、启动、VmHWM、两轮范围/MAD/原值/配对变化与证据摘要见
  `build/verification/design-simplification-20261005/cost-report.md`、`final-evidence.json`、四项
  `*-detailed.json` 及 `formal-run-02/audit.json`。正确性和质量检查通过，不宣称整体稳定提速或
  进程峰值改善。未覆盖 aarch64 实机、生产部署或发布；用户服务、data/ 与离线归档保持不变。
后续分阶段提交见下表，D6 成本未验收的状态保持不变。

### 本轮分阶段提交记录

按用户明确授权分为五个实现提交和一个验收文档提交；每个实现阶段同步生产消费者、测试及现行文档。
共享架构说明按阶段暂存，提交过程未改写已验证的源码。

| 阶段 | 提交 | 内容 |
|---|---|---|
| D1 | `45837d7` | Master 完整快照对账 |
| D2 | `7047375` | 容量配置单来源与明确失败 |
| D3 | `319be7d` | 插件单一选择与预留 RAII |
| D4 | `e1cfe90` | SDK 槽位直接汇总 |
| D5 | `47794bf` | Model 状态清理与领域文档 |
| D0/D6 | 本记录所在提交 | 基线、验证证据及成本未验收边界 |

提交前逐阶段执行 `git diff --cached --check` 并核对文件范围，提交后核对文件指纹。
沿用本轮实际阶段验证和完整质量入口结果，不将其表述为每个中间提交重新完成全量测试。
D6 质量通过、成本未验收；SDK 进程新增峰值归因仍待完成，不宣称整体稳定提速。
用户数据、离线归档及忽略的构建和原始验收证据未纳入提交；未推送、部署或发布。
提交记录及源码指纹核对保存在 `build/verification/design-simplification-20261005/commit-record.json`。
