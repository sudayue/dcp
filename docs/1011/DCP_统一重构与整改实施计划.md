# DCP 统一重构与整改实施计划

日期：2026-10-12。状态：本轮实施与验收完成。本文合并原《重复实现与过度封装整改方案》《基础设施拆分与载荷合同简化整改方案》《插件身份调用入口与任务订阅重构方案》，是本次工作的唯一计划与进度入口。

## 1. 目标、基线与边界

统一基础设施、插件身份、作者调用、HTTP 入口和任务订阅，删除重复技术实现与过度包装。每阶段同步实现、消费者、必要测试和现行文档；完成行为验收后才标记已验收。

当前前置基础是 [任务载荷与执行交付重构](../DCP_1011_任务载荷与执行交付重构方案.md)：输入完整交给执行运行时，根结果直接写入控制端最终预留文件，子结果归父插件结果槽，中间节点有界转发。RPC v8 和旧远端数据链删除已经落实；本次保留并回归这些行为，不重建远端 DataRef、生产者解析、获取租约或消费确认。

目标版本统一为 **5.0.0 / HTTP v4 / RPC v9 / 静态身份库 Schema 8 / 运维投影格式 8**。不实现旧协议转换层；运行组件整套升级。声学 protobuf v1、Model 动态库 ABI、C++17 和现有依赖版本保持。

保留读取租约、任务准入、真实字节预算、任务树、实例隔离、一次完成权及真实退出机制。不引入消息中间件、持久化任务队列或计算重放，不扩展 SQLite、动态库、NetCDF 的通用包装。实施验收阶段不提交、部署或发布；验收完成后，按用户后续要求分阶段提交，不部署或发布。已有数据、离线缓存及无关改动保持。

## 2. 统一接口与职责

### 2.1 基础设施

| 目录 | 职责 | 目标与命名空间 |
|---|---|---|
| infra/file | UniqueFileDescriptor：独占 FD、移动、关闭 | dcp_file / dcp::file |
| infra/crypto | 流式 SHA-256，隐藏 OpenSSL 类型 | dcp_crypto / dcp::crypto |
| infra/storage | FileStore、FileWriter、FileLease、存储错误与快照 | dcp_storage / dcp::storage |
| infra/payload | 纯正文 Payload、有界 PayloadReceiver | dcp_payload / dcp::payload |

提供对应目标别名；FD 使用 INTERFACE，其他目标使用 STATIC，保持 dcp::warnings，Crypto 启用 PIC。Crypto 仅直接依赖 OpenSSL::Crypto 和告警目标；storage 依赖 file/crypto/identity/log，payload 依赖 storage/crypto/identity。四个基础目标最终不依赖 contracts、transport、Platform 或插件实现；业务运行时分别依赖 payload 与 contracts。

UniqueFileDescriptor 保持默认无效、禁止复制、移动转移、Get() 借用和 Close() 报告结果；文件存储和 RuntimeDb 共用，排他锁策略仍归所属对象。

Sha256 采用 Update(const void*, std::size_t)、Finish()、Calculate(std::string_view)，不可复制，结束只能成功一次，结束后拒绝更新；输出固定为 64 字符小写十六进制。载荷、声学映像和 Model 包共用实现。Model 的摘要域、相对路径排序、长度前缀、文件内容及变化复核保留；声学继续读取 /proc/self/exe，各消费者维护自己的错误映射。

Payload 只接受内存字节或 storage::FileLease，删除 schema。保持移动所有权、分块读取、摘要、存储归属检查及受预算约束的 TakeBytes()。PayloadReceiver::Begin/BeginReserved 删除 schema 参数，Finish() 返回完整正文或失败，保留 64 KiB 内存阈值、1 MiB 单块上限、长度/摘要校验、回滚和最终预留文件直接提交。

存储术语统一为 maxFileBytes、maxReaders、activeReaders、readFailures、MarkReadFailed()；平台结果和下载配置键由装配转换，容量值与计费规则保持。BlobStore、JobResultStore 现有别名转向 storage，不增加过渡类。最终退出 src/payload，测试归 infra。

### 2.2 业务合同与线上版本

以精确发布身份及 operation 确定输入输出合同。PluginOperation 维护 inputEncoding/outputEncoding，PluginSelection 只保留发布身份和 operation；删除 PayloadSchema、schema 常量、比较、补齐与转换。ExecutionPayload、任务头、结果元数据按实际需要维护 encoding、正文、长度、摘要和身份，不新建重复 TaskPayload。

ExecutorSuccess 只交付候选字节，Runtime 从受选 operation 建立输出编码和实际回执。编码增加明确未指定状态，未知或缺失不得默认 JSON。输入编码在信任边界核对，业务字段、单位和范围由具体 codec 校验；结果编码、预算、完整性和回执在交付边界复核。

HTTP 使用 v4，操作描述为 input_encoding/output_encoding，结果元数据为 result_encoding。RPC 公共及平台内部协议统一 v9，同步包名、import、生成目标、codec、服务、Probe、工具和消费者；删除字段编号和名称 reserved，新增字段使用消息现有最大编号之后的新编号。旧版本在登记、路由或握手阶段拒绝，不自动降级或重执行。

运维投影格式 8 默认使用 platform_runtime_v8.db，操作表只保存编码。显式复用路径时，仅允许重建经版本与受管标记核验的 v7/v8 投影，未知数据库保持原样；投影不参与调度。静态身份库则按 2.3 升级 Schema 8，不能把两类数据库的迁移规则混用。

### 2.3 插件身份与静态目录

建立公共纯值 PluginId，拥有规范逻辑标识，负责格式、比较与序列化，不含端点、版本或运行状态。内置目录提供 PluginId 类型常量 builtin::kAcoustic（dcp.acoustic）和唯一 HTTP 别名 acoustic；不增加 BuiltinPlugin 枚举。

Model 身份来自权威 JSON 的 function_type + id，例如 PROPOGATION / 1 → model.propogation.1。标识全小写，保留 propogation 拼写；name 不参与身份，跨类型可重复 ID/name，功能类型是可扩展目录值。归一化组合冲突拒绝导入。

Schema 8 的 plugin 保存 plugin_id、display_name、adapter、function_type、model_id；Model 组合字段完整、唯一且与身份一致，内置不填写 Model 字段。plugin_release 按 (plugin_id, version) 唯一，维护摘要与外部名称/版本；未取得包内容可为空摘要，绑定后禁止覆盖。删除两级静态 enabled、禁用查询和 kDisabled，保留实例 enabled_operations。

config/PROPOGATION.json 及显式目录清单中的后续 JSON 是唯一目录来源。打包不按文件名推断类型；构建数据库和安装复用同一导入规则，覆盖当前全部 14 条记录，删除固定 13 条检查与手工 plugin_data.sql。重复导入幂等，失败整批回滚，不删除清单外已有发布。内置通过公共定义及组件 manifest 登记。

实际 Model 包选择目录记录绑定生成的 plugin_id，描述和实例 YAML 保存该身份；启动与 verify 按身份、版本、实际摘要查询。model_info.json + lib/ 不变，已有 function_type/id 用于一致性核验，不为登记改写包内容。

迁移工具扩展 7→8：当前名称式身份提供明确映射，未知站点要求显式映射，不能按 name 猜测；保留摘要和发布，规范版本，归并时核对元数据与摘要，冲突中止。保留 --check-only，先备份，失败保留原库；旧迁移用于读取历史结构，新运行链只接受 Schema 8。

### 2.4 HTTP、作者调用与发布选择

根入口：POST /api/dcp/v4/plugins/{plugin}/{operation}，body 是原始 JSON 或 protobuf。仅声明且启用的 Public 操作可作为根调用，calculate/query/submit 不按名称推断执行机制；统一异步 Job，接纳返回 202。保留状态、取消、结果下载和 metrics，响应包含关联 ID、实际发布、回执和结果元数据。

删除旧 /{plugin_id}/jobs 提交及八个元数据头：DCP-Plugin-Version、DCP-Package-Digest、DCP-Operation、DCP-Input-Schema、DCP-Input-Schema-Version、DCP-Request-Id、DCP-Timeout-Ms、DCP-Max-Result-Bytes。平台生成关联 UUID，platform.invocation.timeout_ms 默认 120000，期限从 HTTP 入口开始。Content-Type 缺失或重复为 400，不支持或不匹配为 415；保留正文、读取预算和未压缩限制。结果预算取支持输入的实际容量中最大可用预算，并受平台结果上限约束，调度同时核对输入和输出预算。

作者入口为 WorkflowContext::ForPlugin(PluginId) 返回 PluginCaller，Call(operation, std::string params) 返回 ExecutionOutcome。句柄借用当前上下文，不能跨线程或越过工作流返回；输入、输出编解码由业务负责。删除 OperationRef、类型化 encode/decode 包装及作者侧精确版本/摘要参数。单次、集合及惰性窗口使用同一目标句柄，保留窗口、失败策略与结果索引，准备/解码/消费在父 activity 中执行。Compute 不派生子任务；Workflow 等待归还 activity，恢复前重新取得。

Workflow 可调用已登记 Public 能力，跨插件 Internal 依赖仅声明 PluginId，同插件内部调用沿用根发布。

节点目录维护语义版本索引与共享不可变快照：支持 1/1.0 简写、Model V/v 前缀及预发布排序，构建元数据不影响优先级，非法版本拒绝。同语义版本的在线实例必须使用相同版本文本、摘要和操作合同，避免别名分裂精确发布与容量。根接纳冻结最高在线发布快照，整树复用；新版本只影响新 Job。最高发布缺操作、容量不足或冻结发布失效均失败，不回退。实例按容量、负载和轮询选择，建立绑定后目标固定。HTTP、Call 和任务协调共用权威规则。

### 2.5 订阅、交付和真实退出

流程：调用 → 冻结操作/发布 → 建立绑定 → PublishTask → FetchTask → 完整输入 → 一次授权 → 本机 Compute/Workflow → ReportTaskResult → 调用方完整校验并确认。

execution 在现有任务绑定中维护有界待领取索引，仅存元数据与传输会话，不积压完整输入，不建立算法等待队列。按选定实例投递，一个任务一个消费者；每实例最多一个等待 FetchTask，长轮询上限 30 秒，使用 bthread::ConditionVariable 与谓词等待，发布/关闭/取消/实例失效唤醒。任务数和真实字节统一计费，满额拒绝；输入接收后归 Runtime，执行等待仍归 Compute 队列或 Workflow 会话。

投递状态 Queued → Offered → Receiving → InputReady → Authorized → ResultReceived → Reported 与业务终态、算法返回和真实排空独立。发布成功仅表示接纳，领取仅交付传输信息；插件先预留资源，完整输入后领取一次执行权，授权/取消/关闭在同一同步边界竞争。发布确认丢失查询同一任务；领取丢失按原 fetch_id 查询原 offer 或 fetch_pending，执行授权丢失只查询原任务并扣除总耗时。结果接管确认幂等，重复回报不重复完成。已授权失联标记可能继续，不自动重投；未知状态不证明退出，迟到结果不覆盖终态。

control→execution 使用发布 RPC，combined 直接调用相同方法。删除主动插件 Execute 网络链，本机 Runtime 的算法执行接口保留。小正文内联，大正文复用现有有界流和背压；根结果直接写最终预留文件，子结果归父运行时，中间节点不建立完整仓库。待确认结果和通信捕获有界，满额停止新增领取。

停止：关闭发布与领取 → 取消排队及在途业务 → 保留结果/退出控制通道 → 排空真实执行和通信尾部 → 释放存储。重复 Stop 共用首次绝对期限，超期保留整代资源；不能在完成回调等待自身排空。重启只清理受管缓存，不恢复旧 Job。

### 2.6 重复实现与封装整改

流入口复用 IsCanonicalSha256 / IsValidIdentifier，不在基础设施引入 contracts 依赖。日志宏保持名称、printf 格式及 Release DBGLOG 消除；should_log 或 should_backtrace 成立才求值/格式化，业务副作用移出日志。删除 SourceBasename 与手工创建父目录代码，复用 spdlog。

NodeExecutionClient 最终仍为单字段通道项时直接持有 shared_ptr<brpc::Channel>，保持缓存键、指针身份比较和在途保活。TaskExecutionPort 当前已含 execute/executeTask，不能按旧单字段假设删除；订阅收口时删除旧操作，仅在最终没有独立组合职责时简化。

TaskInvocationClient 的不抛完成路径可使用 brpc::NewCallback 绑定 shared_ptr<Call>，发起方所有者保留到调用返回，捕获释放计入通信尾部。NodeExecutionClient / PluginClient 的可抛自销毁 RAII 回调及服务端 Reply 保留必要释放职责；若网络链替换使其无消费者，直接删除，不重建旧封装。

BinarySearchGT / FindRoot 使用 std::upper_bound，分别保留末端夹取与超过末项返回 0、空轴/单点/精确命中的边界规则。WritePacked 保留字段头、长度与容量检查，正文用 protobuf WriteDoubleArray 直接写最终缓冲；internal::WireFormatLite 仅在 codec 实现，不创建第二份完整结果数组。

## 3. 阶段与覆盖对应

| 阶段 | 完整行为与完成条件 | 原计划覆盖 |
|---|---|---|
| S0 合并与基线 | 唯一计划、前置状态、对照样本、工作区保护与可构建基线 | 三份计划的目标/启动条件 |
| S1 基础能力与公共规则 | FD/Crypto/Storage，摘要消费者，日志与流校验；三程序可构建，相关回归通过 | 基础设施阶段 1；重复整改 S1/S2 |
| S2 身份与静态目录 | PluginId、内置目录、JSON/manifest、Schema 8、迁移、包绑定；幂等与冲突回滚通过 | 身份订阅阶段 1 |
| S3 合同、入口与版本切换 | 纯正文、schema 删除、HTTP v4/RPC v9/投影 8、PluginCaller、发布冻结与权限；三角色/根子任务可运行 | 基础设施阶段 2；身份订阅阶段 2 |
| S4 插件订阅与完整交付 | 发布/领取/授权/结果回报、旧主动网络链退出；一次执行与完整结果所有权通过 | 身份订阅阶段 3/4 |
| S5 重复实现与封装收口 | 最终客户端/端口/回调、STL 查找、protobuf 编码、旧目标清除、测试 infra 归类 | 重复整改 S3/S4/S5；基础设施阶段 3 |
| S6 整体交付验收 | CMake、门禁、配置、工具、指标、安装包及现行文档；完整验证无未关闭的范围内事项 | 三份计划最终验收与收口 |

阶段顺序 S0→S1→S2→S3→S4→S5→S6。S3/S4 是可运行开发检查点，中间产物不部署或发布，不要求跨阶段二进制互通；最终运行链只保留完整 v9。SHA-256 统一只在 S1 实施一次。

## 4. 验证与交付

每阶段使用 build.sh / run_tests.sh，先 --list 核对非空选择，再运行最小充分回归；执行改动手写文件 LLVM 18 格式、必要 tidy、git diff --check。公共接口、协议、生命周期与 CMake 改动覆盖消费者和集成。

必需场景：FD 析构/移动/显式关闭/锁寿命；摘要空输入、abc、NUL、分块、重复结束/结束后更新、固定 Model 包和实际声学映像；日志屏蔽不求值/backtrace/Debug-Release/来源/目录创建与打开失败；文件阈值、空正文、短输入、超限、错误摘要、撤销/替换、Store 销毁后读取、最后使用者释放和额度归还。

身份与安装覆盖跨类型重复 ID/name、组合冲突、14 条目录、未来类型、初装/幂等/回滚/旧库迁移/未知映射/摘要冲突；HTTP 与 Call 覆盖原始 JSON/protobuf、别名与多操作、旧提交拒绝、编码/大小/预算、Public/Internal、Compute 禁止派生、集合窗口；选择覆盖数字版本/简写/预发布/同版本冲突/轮询/冻结后升级和失效。

订阅与交付覆盖空队列、通知先到、虚假唤醒、并发领取、取消/关闭竞争、确认丢失、旧实例回报、停止唤醒、分块中断、磁盘不足、摘要/长度失败、背压、确认幂等、真实尾部和最后使用者释放。完整业务覆盖 combined、同节点分离、远端 control/execution，Single/ACT/MIX、真实 Model、嵌套 Workflow、大结果、取消及非协作计算退出。

查找使用明确期望索引表；科学验收沿用 18 组冻结夹具及 1/2/4/8 线程矩阵；编码验证小结果字节、标准 protobuf 消费者、大矩阵内存和非法结果拒绝。

最终 Debug/Release 使用非空全量选择覆盖必需目标；失败修复后复验失败及受影响目标，不重复已通过且未受影响的检查，全量失败和后续复验分别记录。两模式依赖门禁通过；ASan/UBSan 覆盖所有权、订阅、交付和停止真实尾部，沿用既有必要抑制。模块迁移后不使用已退出的 data/payload suite；infra 覆盖新的基础测试。指标从权威任务记录派生待领取、输入、授权、待确认结果和实际通信，不复制调度状态。

正式命令：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --list
./scripts/run_tests.sh debug -- --parallel 3
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
./scripts/build.sh release
./scripts/run_tests.sh release --list
./scripts/run_tests.sh release -- --parallel 3
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
git diff --check
```

冻结文档与打包输入后运行组件包/安装消费者，防止验证期间修改输入。实际命令、命中数量、失败及复验、未覆盖范围写入本文和 [verification.md](../verification.md)。已通过且未受后续改动影响的结论不重复验证；历史记录和临时探针不替代本轮验收。

## 5. 实施记录

| 阶段 | 状态 | 当前证据与剩余事项 |
|---|---|---|
| S0 | 已完成 | 唯一计划与索引已建立，原三文件已合并退出。WSL Git 基线、Debug 正式构建、声学描述及科学夹具摘要保存完成。 |
| S1 | 已验收 | FD/Crypto/Storage、三类摘要消费者、日志及流校验已迁移；正式程序构建通过，Debug 76/76、架构守卫 33/33，Release FD/摘要/日志/Model 包 4/4，依赖门禁、格式及关键单元 tidy 通过。实际声学摘要独立核验，24 个科学/字节夹具未改。 |
| S2 | 已验收 | PluginId、内置常量、14 条权威 Model、Schema 8、显式绑定、7→8 迁移及安装目录交付完成。目录工具 16/16，身份/Model/CLI 6/6，显式 optional 调整后 2/2；组件包初次暴露旧夹具身份，同步后 1/1（116.73 秒）；门禁、格式及关键单元 tidy 通过，未添加抑制。 |
| S3 | 已验收 | 纯正文位于 infra/payload；schema、类型化作者包装及旧提交入口删除；统一5.0.0/HTTP v4/RPC v9/投影8、编码、PluginCaller、最高发布整树冻结。三角色、根/子、真实Model及HTTP边界均纳入本轮两模式完整选择，失败消费者修复后专项通过。 |
| S4 | 已验收 | 正式Publish/Fetch/完整输入/一次授权/Report唯一链成立，发布、领取、授权和结果确认丢失均查询原关联且不重放。本地/远程失败政策统一；原失败码确认、最后回收、迟到取消及观察快照与授权竞争均有回归。真实三拓扑Single/ACT/MIX、大结果、嵌套、非协作退出及停止通过。 |
| S5 | 已验收 | 删除无消费者的主动执行、内联RPC、端口/包装、旧配置和测试辅助；通道直接持有真实Channel，失败只退休原条目；upper_bound与protobuf packed编码完成。18组科学夹具1/2/4/8线程矩阵两模式通过，24科学/字节基线未改。 |
| S6 | 已验收 | 实现、消费者、配置、CMake、探针、指标、AGENTS与现行文档同步。Debug完整选择112/113后失败项连续5次专项通过；Release111/113后竞争修复100次、阻塞退出10次及两模式受影响2/2通过。两模式依赖门禁、198个改动文件格式、必要tidy、ASan/UBSan35/35及最后3/3通过。最终文档冻结后的包/安装消费者两模式各2/2，119.88/80.76秒；实际证据和边界见verification，不称单次全量全绿。 |

范围内实现与交付验收项均已关闭；完成依据为本轮完整选择加失败及受影响项的修复复验及最终包专项，原全量失败日志保留。
Debug一次多节点模型进程启动退出1，独立连续5次未再复现，未证明该次启动失败根因；该事实保留为验证限制。
用户要求保留的PluginContract两文件排版不纳入198文件格式通过结论，其中已有尾空格仍使整个工作区diff检查非零。
未覆盖完整TSan、ARM实机、多机器网络或默认禁用的RSS/容量性能专项；不作为这些范围的完成证据。

2026-10-12 按用户后续要求整理为五笔提交：S0 计划与索引、S1 独立基础能力、S2–S4 身份/合同/订阅整链、
S5 数值与重复实现收口、S6 现行文档与验收记录。Schema 8、身份读取器和 v9 消费者共同切换，避免不兼容中间组合。
用户独立的 PluginContract 业务与排版改动保留在工作区，不纳入本轮提交；数据和离线缓存不纳入提交。
提交整理仅补充两处新增文件末尾空行检查，并用实际 C++17/-Werror 参数编译局部暂存合同；不重复全量测试。

本次构建基线命令：`./scripts/build.sh debug`，2026-10-12，退出 0，正式构建无需增量编译；不把该结果当作后续改造通过证据。
