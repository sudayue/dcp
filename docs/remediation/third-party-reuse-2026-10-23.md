# 2026-10-23：既有第三方库能力复用审查与整改

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

> 范围更正：首轮“八类整改”只是第一批已确认的局部复用，不能据此宣布业务实现已经完整排查或所有问题关闭。
> 用户复核后继续进行了下述业务路径补审；原“保留”结论须区分整个业务合同与内部仍可复用的局部实现。

## 目标、边界与验收

按当前 `cmake/DcpModules.cmake` 的职责审查生产模块，区分可用现有库配置或接口替代的重复机制，
以及库不了解的业务规则、所有权和生命周期。仅整改已确认的同义实现，不增加第三方依赖、不升级版本、
不调整 HTTP v4/RPC v13、Model ABI、BTL1 或数值原核，不提交、部署或发布。

阶段依赖为：确认当前依赖和工作区基线 → 分模块核对库源码及消费者 → 整改完整行为并补必要回归 →
统一编译、格式、静态检查及消费者验证。主要风险是误删绝对期限、将通信完成当作实际退出、
复用 SQL 语句后串用可空字段，以及改变线上的控制帧或 BTL1 字节；对应验证见下文。

开始时工作区已有合同、平台执行、Model、通信和测试等未提交改动，本轮保持其内容。
原始差异与状态保存在 `build/verification/third-party-reuse-20261023/baseline.patch`、`baseline-status.txt`。
下文只将本轮实际修改归为整改，既有实现和历史验证不作为本轮新增成果。

执行期间，另一项载荷内存保留整改持续新增 `infra/memory`、配置与公共接口，并修改相关头文件。
本报告的审查基线为包含原有合同改动的 `26518bf231811a2ee1e4a7ff7e1ac7ea9de92040`；
首轮 Release 最终验证使用该基线加 `reviewed-source.patch` 的独立源码快照，排除并行整改的未完成内容。
快照位于证据目录的 `snapshot/`，仅复用现有离线依赖；未覆盖主工作区或移动/回退其文件。
并行新增的模块及接口不在首轮逐模块结论内，也不能从首轮快照通过推导其组合状态已通过。
后续补审另建 `followup/snapshot/` 验证当时的新接口组合，结果及限制见文末，不能混用两批证据。

## 依赖依据

依据 `conanfile.py`、`cmake/DcpDependencies.cmake` 与当前构建的 CMakeDeps 包目录，核对固定的
brpc 1.18.0、protobuf 6.33.5、stduuid 1.2.3、SQLite 3.45.0、yaml-cpp 0.8.0、
nlohmann_json 3.12.0、spdlog 1.14.0、OpenSSL 3.0.14、Eigen 3.3.8；
gflags、LevelDB、zlib 及 GTest 保持现有用途。

关键接口证据均来自当前依赖头文件/源码：

- stduuid `uuid.h::basic_uuid_random_generator`：借用调用方引擎，负责随机字节、v4 和 variant。
- brpc `channel.cpp::Channel::CallMethod`：Controller 未设置时继承 Channel 的 timeout、max_retry、backup。
- brpc `callback.h::FunctionClosure1::Run`：执行绑定函数后自删除，绑定参数覆盖整个回调。
- butil `iobuf.h::IOBufAsZeroCopyInputStream/OutputStream` 与 protobuf `MessageLite`：直接消费/生成分块缓冲。
- SQLite `sqlite3.h::sqlite3_reset`：复用编译结果，保留绑定；因此本轮每一行仍完整覆盖全部参数。
- butil `sys_byteorder.h::ByteSwapToLE32/64`：从宿主端序转换为固定小端。
- brpc `butil/strings/string_util.h::StringToLowerASCII`：原地 ASCII 转换；该函数在全局命名空间。
- butil `memory/scope_guard.h::MakeScopeGuard`：离开作用域执行，成功后 `dismiss()` 取消。

## 首轮逐模块结论

“保留”表示未确认现有依赖提供合同等价且有收益的替代，不表示证明模块没有任何其他问题。
下表保留首轮判断过程；业务补审 B01～B16 已纠正其中过粗的结论，以文末的具体路径和验证为准。
审查覆盖生产实现、相关接口与消费者；未逐行审计所有测试、生成代码和冻结的外部原核。

| 模块 | 当前实现与判断 | 本轮处理 |
|---|---|---|
| infra/config | `YamlReader` 已使用 LoadFile、Clone 和 `as<T>()`。yaml-cpp 的 `as<T>(fallback)` 会在类型转换失败时回退，违反当前类型错误必须失败的合同。点路径和诊断属于项目行为。 | 保留严格转换；不以默认值吞掉错误。 |
| infra/log | 已用 spdlog 滚动 sink、目录创建、来源信息和等级判断。`level::from_str` 对未知值返回 off，还接受 trace/critical/off，不能替代受限配置集合。 | 保留严格等级解析和现有原生 sink。 |
| infra/identity | 原先手工展开 PRNG 字节并设置版本和变体；stduuid 已有相同职责的随机生成器。 | 已改原生生成器；保留完整根熵、线程派生、fork 检测和严格小写 v4 校验。 |
| infra/crypto | 已通过唯一 Sha256 适配使用 OpenSSL EVP；一次结束、错误映射和固定小写无分隔摘要仍需维护。 | 保留。 |
| infra/file | 独占 FD 的移动、撤销所有权及 close 错误返回是接口合同；改用 brpc 文件对象会扩大窄目标依赖。 | 保留无堆分配的 RAII。 |
| infra/net | 固定地址、广告地址和允许列表各有约束；hostname2endpoint 会解析 DNS，不能替代纯语法校验。 | 保留地址策略和 CIDR 判断。 |
| infra/storage | 目录排他锁、代次清理、容量预留、无覆盖提交、inode 复核和读取租约不是通用文件读写接口提供的整体能力。 | 保留 FileStore/FileWriter/FileLease。 |
| infra/payload | 已复用 FileStore；内存/文件所有权和完整接收后的交付属于载荷合同。 | 保留。 |
| infra/process | `/proc/self/stat` 原始启动 tick 与复杂 comm 解析无已引库等价接口；失败不能伪造身份。 | 保留。 |
| contracts/值规则 | 已共享操作查找、完整值比较、失败事实构造和广告校验。版本合同允许简写/v 前缀并比较任意长度数字段，现有库无等价 semver 接口。 | 保留；不将值目标引向 brpc/protobuf。 |
| contracts/protocol | 已共用 DcpProto 与 protobuf::protoc，每个 Proto 只生成一次。 | 保留项目唯一生成和归属约束。 |
| transport/ExecutionCodec | protobuf 负责线上结构编码，DCP 仍需核对业务枚举、准确实例、预算和失败事实；反射比较不能代替业务合同。 | 保留适配层，避免重复业务解析。 |
| transport/TaskInvocationClient | 已拥有 Channel、Controller、请求与响应；私有 Channel 已设置禁重试/备份，五处 Controller 设置重复。 | 删除五处重复固定配置；保留动态超时、领取丢失查询、报告确认和实际排空。 |
| transport/TaskStream | 多处控制帧经 SerializeAsString/IOBuf 字符串中转，另有仅保活、自删除及异常隔离的自定义 Closure。 | 已直接用 ZeroCopyStream；已改 NewCallback，保留标签、大小、字段、关联、异常和捕获尾部。大正文仍按既有路径处理。 |
| platform/application | 单一组合根、角色装配、启动回滚、独立 HTTP/RPC 停止顺序及 readiness 属实际依赖顺序；配置工具已用 yaml-cpp/JSON。 | 保留。 |
| platform/api | 已用 brpc 原生 HTTP Server、ProgressiveReader、ClosureGuard；Normalize 的逐字节 ASCII 大小写转换可由 butil 原地接口替代。头阶段接纳、共享字节预算、绝对期限和下载租约仍属应用合同。 | 大小写转换改用 StringToLowerASCII，保留仅 SP/HT 的裁剪及媒体类型白名单；10-22 已有复用不重复记为本轮整改。 |
| platform/job | Pending 接纳回滚守卫仅维护作用域清理和成功取消，现有 butil 已提供；队列和结果写入仍管理不同资源尾部。 | 已用 MakeScopeGuard 取代专用 AdmissionGuard；队列和结果写入保留。 |
| platform/task | 节点客户端的固定重试/备份设置逐 RPC 重复；任务树冻结、绑定和剩余期限不能交给 RPC 默认超时。 | 固定政策集中到私有 ChannelOptions；保留逐次期限收紧、原任务查询和不重发约束。 |
| platform/node | Probe 的 Controller 超时/重试与私有 Channel 完全相同。目录完整报告跨 RPC，登记票号清理与完成回调有明确顺序。 | 删除 Probe 两处重复设置；保留报告事务、绝对期限及登记清理顺序。 |
| platform/execution | 私有插件 Channel 的禁重试/备份重复逐次设置；准入、实例换代和真实退出是权威业务状态。 | 固定政策集中到 ChannelOptions；保留每次握手剩余期限及准入/实例政策。 |
| platform/projection | 插件及操作 INSERT 在循环内反复 prepare/finalize；SQLite 已支持 reset 后重绑执行。 | 同批插件/同实例操作分别只编译一次，逐行完整绑定全部 19/8 个字段，包括 NULL；事务和故障回滚保留。 |
| plugins/framework/api | 已复用公共广告与进度校验；Call、惰性窗口和作者结果是领域接口。 | 保留，不引入传输依赖。 |
| plugins/framework/application | 已复用 YamlReader、日志配置、UUID、进程身份和 SQLite 查询。宿主先排空算法/作者资源再关闭登记和 Server，Server Join 不覆盖出站流及算法退出。 | 保留依赖顺序和静态身份读取边界。 |
| plugins/framework/registration | 注册/续租 Controller 重复相同 Channel 超时；跨多次 RPC 的心跳、失租重登记与退避不是单次 RPC 自动重试。 | 删除两处重复超时；保留 RegistrationSession。 |
| plugins/framework/delivery | 已用 ClosureGuard 和 protobuf descriptor。确认查询恢复原报告，握手结束不证明输入或算法尾部释放；停止时 RPC 期限会动态收紧。 | 保留。 |
| plugins/framework/execution | 已用 bthread 同步；节点+实例额度、父子调用让出/恢复、惰性结果消费、通知与真实退出均超出通用线程池/单消费者 execution_queue 合同。 | 保留业务状态、预算和排空。 |
| plugins/framework/input | SAX 预检计算 DOM 预算/深度/取消，后续才建 DOM；json::accept/parse 没有等价的事前字节预算选项。快照按正文/保留期/原子文件发布，不等价于日志 sink。 | 保留两阶段处理及快照策略，继续复用 JSON SAX、EVP 和文件接口。 |
| plugins/model | 已直接用 json::accept、dlopen/dlsym/dlclose 和 RAII/free。有界包读取、路径归属、NUL、整数上限与先于加载的 ELF 诊断属于外部 ABI 边界。 | 保留。 |
| plugins/FastAcoustic | BTL1 32/64 位逐字节移位与既有 butil 固定小端转换重复。 | 已用 ByteSwapToLE32/64 + memcpy；保留 12 字节头、binary64 位表示、数值与预算，补齐测试消费者显式依赖。 |
| resources/fastaf 接入 | 原核使用 Eigen；适配层管理常驻原生线程池、组退出、取消和峰值预算。bthread execution_queue 为单消费者，不能等价替代。 | 冻结原核不改，保留适配合同。 |
| CMake/Conan | 已使用 CMakeDeps、Toolchain、protobuf::protoc、GET_RUNTIME_DEPENDENCIES 和 Conan 原生缓存。目标角色与 Proto 唯一生成是额外项目约束。 | 不新增依赖或机械替换。 |
| scripts/build、deploy、ci | 已用 json/sqlite3/hashlib/tarfile/shutil/subprocess/pathlib。摘要分块是库调用的有界输入；Python 基线 3.10，不能直接用 3.11 的 file_digest。原子文件替换和整体安装回滚含不同持久化/恢复边界；executescript 会提交已有事务，不能替代逐语句目录导入。 | 保留；不为共用几行摘要把构建、离线校验与部署模块互相耦合。 |

## 整改后的完整行为与取舍

1. UUID 仍在首次生成时从系统取得根熵，各线程及 fork 子进程重新派生；仅随机字节布局交给库。
   生成器借用同一对象的引擎，因此禁止复制；每线程增加一个库 shared_ptr 控制块，不增加逐次控制块分配。
   随机序列本身不是固定外部合同，不承诺新旧序列逐位一致。
2. 固定 RPC 配置由 Channel 维护；需要根据原绝对期限动态缩短的 Controller 设置全部保留。
   TaskStream 允许外部注入 Channel，因此仍在该公共边界强制禁重试/备份，不假定调用方配置正确。
3. 控制帧直接读写分块 IOBuf；读取只修改共享块的局部视图。保持整个 protobuf 消费、帧上限及关联检查，
   不将正文变成控制消息，也不改变正文预算。NewCallback 绑定拥有型 Handshake，异常在边界隔离后正常返回，
   Controller、消息、Channel 与排空凭证仍保留到真实 RPC 尾部。
4. SQLite 语句仅在当前批次内复用，每行完整重绑，包括禁用操作与未知进程身份的 NULL；没有跨事务缓存，
   任何 SQL/绑定/重置失败继续触发原事务回滚。编译次数由逐行降为每非空批次一次，未据此宣称端到端性能改善。
5. BTL1 将宿主端序转换为小端后 memcpy，避免未对齐存储；double 仍先复制到 uint64 位表示。
   Job 接纳仍在队列接受之后才取消 Pending 回滚，失败和异常路径继续释放相同预留。

## 验证与剩余边界

本节先保留首轮证据，后续补审的具体实现和新验证单独记在文末，不用旧通过代替新结果。

证据目录为 `build/verification/third-party-reuse-20261023/`，精确命令及文件列表保存在 `commands.txt`。
两个 `run-*-suites.sh` 在独立 user/network 命名空间中仅开启 loopback，撤销额外 capabilities 后
调用正式 `scripts/run_tests.py`，七个集合为 infra、contracts、transport、platform、plugin_framework、model、fast_acoustic。

| 实际命令与范围 | 结果与证据 |
|---|---|
| 共享区 `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug`；`unshare --user --map-current-user --net --keep-caps bash build/verification/third-party-reuse-20261023/run-suites.sh debug` | 生产构建通过，七套件 **102/102**，CTest 112.85 秒；`debug-build.log`、`debug-suites.log`。这是并行内存改动扩展前的构建证据。 |
| 首阶段共享区 Release 七套件 | **102/102**，103.86 秒；`release-suites.log`。此后又修改 Job 回滚、HTTP ASCII 和客户端配置，因此最终结论使用下面快照复验。 |
| 快照 `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 bash scripts/build.sh release` | 从独立源码完成 181 步生产构建，三个正式程序成功链接；`snapshot-release-build.log`。 |
| 原工作区 `unshare --user --map-current-user --net --keep-caps bash build/verification/third-party-reuse-20261023/run-snapshot-suites.sh` | 快照七套件 **102/102**，CTest 104.17 秒；`snapshot-release-suites.log`。含流/Relay、注册、节点、Job、投影、Model、声学和 HTTP 系统消费者。 |
| 快照 `python3 scripts/verify.py format`，显式选择本轮 17 个手写文件 | 通过；`snapshot-format.log`。 |
| 快照 `python3 scripts/verify.py tidy --mode release`，显式选择 11 个生产及 3 个测试编译单元 | 全部通过；`snapshot-tidy.log`。同源 FastAcoustic 的两个消费者均被分析。提示级诊断保留，没有关闭 -Werror 或增加目录豁免。 |
| 快照 `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查通过；`snapshot-dependencies.log`。 |
| 快照 `sha256sum -c ../reviewed-source.sha256`；限定本轮文件 `git diff --check` | 18 项源码/构建摘要一致，差异检查通过；`snapshot-source-check.log`、`diff-check.log`。 |

新增/扩展回归包括：分块建流头解析且不修改附件、截断/非法尾字节拒绝；64 KiB 分片失败控制帧经 Relay
保持完整诊断、一次 ACK/完成及双方排空；登记和续租均继承 Channel 超时且只发一次；SQLite 同一语句
从有进程身份到 NULL、从启用操作到禁用操作时字段互不污染；HTTP 混合大小写和 SP/HT 的媒体类型识别。
原有 Job 预留回滚、队列拒绝/关闭、UUID 熵源失败/热线程/fork、BTL1 独立头字节与串行完整正文回归继续通过。

失败和未覆盖项单独保留：

- 首轮 Release 编译与控制帧修改交叠，旧 Packet 引用失败；`release-suites-attempt1.log`，未运行测试。
- 首次 Debug 编译暴露 ASCII 库函数实际位于全局命名空间，已改为 `::StringToLowerASCII`；
  `debug-build-attempt1.log` 保留，不计为通过。
- 最终共享区 Release 配置被并行新增但尚未登记职责的 `infra/memory/MemoryBudget.cpp` 阻断；
  `release-build.log`，没有覆盖或替另一项整改补齐其未完成内容。
- 首次共享区静态检查既包含上述旧命名错误，也在并行头文件写入期间读到未闭合注释/声明；
  另两个测试文件的未修改语句触发既有阻断：HTTP 测试的 optional 断言识别、未使用捕获，以及投影测试的
  非法枚举故障注入诊断。`tidy.log`、`tidy-errors.txt` 保留；这轮不算通过。后两文件的完整静态检查
  首轮时未通过，曾列为 P2 验证维护项；业务补审已实际复查关闭，具体修改和新证据见文末。
  未将这些诊断据为已复现运行时缺陷，也不为本轮接口复用扩大重写整个测试文件。
- 主区后续修改 JobService 和 FastAcoustic 输入生命周期，相关复用代码经只读对比仍保留；
  没有把快照整文件复制回主区。快照结果不能证明并行 MemoryLease、Payload 和插件请求接口的最终组合状态。

未执行脚本全套、Sanitizer、ARM 实机、部署、发布或提交；分配失败注入、SQLite bind/reset 硬错误注入及
第三方库内部实现的全面安全审计也不在当前验收中。当前结论是八类已确认重复机制完成本轮整改并有上述消费者证据，
不是全仓无缺陷或全部静态诊断清零的证明。

## 业务路径补审与遗漏整改

### 首轮结论的纠正

从业务实现看，首轮主要修改 Job 接纳回滚、运维投影写入和声学编码；其余多为基础设施和通信整理。
把这些概括为八类是机制分类，不能等同于八个业务模块已经充分整改。补审确认原先的部分“保留”判断过粗：
库不能管理整个业务生命周期，不代表其中的正文处理、结果映射、操作查找和时间转换也必须重复实现。

本阶段直接复用已存在入口；仅两个 RPC 的相同线上投影缺少统一写入口，补全现有 ExecutionCodec，
与既有读取接口对称，不新建包装层、继承体系或运行状态。所有精确补丁保留并行的内存/持久存储改动。

| 编号 | 具体重复实现或缺口 | 直接复用与整改 | 必须保留的行为 |
|---|---|---|---|
| B01 | NodeRegistration 四个失败分支手动撤销票号，诊断构造/目录提交异常未覆盖 | `butil::MakeScopeGuard` 统一撤销；成功仍在原锁内删除并 dismiss | 新票号不能被旧请求删除；通知在票号锁外。提交异常仍向原边界传播。 |
| B02 | NodeDirectory 默认操作另存 sole/canonical/multiple，并另扫启用集合 | `FindPluginOperation` 与 `PluginAdvertisement::FindOperation` | calculate 优先、唯一操作回退、禁用不换其他操作、先容量后编码及跨实例结果预算汇总。 |
| B03 | 节点报告每加入一项就重算整个块，溢出项删掉后再次转换；接收逐块精确 reserve | protobuf `WireFormatLite::TagSize/MessageSize` 累加，暂存单项后 Swap；容器范围 insert 维护增长 | 仍只有一块和一个候选；计入 varint 与 finish，发送前完整 ByteSizeLong 复核；原报告期限、事务及内存预留不变。 |
| B04 | 内存任务正文先 Read 到 vector 再复制进 IOBuf | `Payload::MemoryBytes()` + `IOBuf::append_user_data` | 库内最后一个块持有发送源，正文及租约先释放，再归还队列额度；文件读取缓冲仍计费。 |
| B05 | 收到正文后先整体 copy_to string，再交接收器二次复制/写盘 | `IOBuf::backing_block` 逐块同步交给已有 `PayloadReceiver::Write` | 整帧上限先校验；跳过标签的局部视图不改原帧；空帧、失败回滚及完整接收才交付不变。 |
| B06 | Metadata 提前 substr 可能切断中文，后续 Codec 已看不到原字符边界 | `butil::TruncateUTF8ToByteSize` | 短消息原样；说明是文本，diagnostics 是 bytes，后者继续按字节截断。 |
| B07 | TaskCoordinator、NodeExecutionService、TaskStream 三份 steady→system→timespec 换算 | `butil::nanoseconds_from_now`，固定 10ms 用 bthread `wait_for` | 单调绝对截止点、循环重采样、纳秒精度和实际排空不变；最大期限新增消费者验证。 |
| B08 | JobRegistry 从展示状态枚举重复推导成功/失败终态 | `JobRecord::Result()/Failure()` | 终态等待、成功结果与失败结果的错误码和读取权保持。 |
| B09 | ReserveTarget 成功后又比较发布和操作名 | 删除已由 `PluginAdvertisement::CheckCapabilities` 保证的恒真复核 | 准确插件实例、操作编码/结果上限、阻塞授权后的代次和租约复核全部保留。 |
| B10 | 控制/执行两个子调用 RPC 重复写相同 SelectedOperation 八字段 | 补全 `ExecutionCodec::WriteSelectedOperation`，两个消费者调用同一转换 | RPC 各自确认会话并核对正剩余期限；Codec 不采时钟或再校验冻结合同；接收端继续扣本跳耗时并收紧期限。 |
| B11 | PluginRuntime 手工比较发布 pluginId/version | 既有 `PluginRelease::operator!=` | 仍在原位置拒绝，错误优先级不变。 |
| B12 | ChildCallSession 手工拼失败摘要的代码、诊断、外部码和可能继续事实 | `PluginExecutionContext::Failure(outcome)` | 包括惰性消费失败在内，原有 executionMayContinue 事实不能丢失。 |
| B13 | JsonInput、ModelPlugin、FastAcoustic 手写可选停止闭包短路查询 | `PluginExecutionContext::StopRequested()` | 原方法只查询同一闭包，不采时钟、不吞异常；各业务的期限检查顺序和失败码保持。 |
| B14 | InputSnapshotWriter 对单个完整 requestId 手动构造/Update/Finish | `Sha256::Calculate(requestId)` | 仍计算完整原字节，含 NUL 的输入长度、摘要及最终命名保持。多段摘要避免拼接的场景不改。 |
| B15 | Payload 文件 TakeBytes 与 MakeHot 重复完整读取循环 | 文件 TakeBytes 调用既有 `MakeHot({})` 后移出同一字符串 | 大小上限仍先校验；读取失败保留原文件租约。不能反向调用，否则 MakeHot 实际容量预留失败会提前丢文件。 |
| B16 | FileStore 发布内存正文转 read callback，再经 vector 搬运到 Writer | `BeginWrite/Write/Commit` 分块借用原 string_view | 空正文、expectedToken、发布前后同步、持久化及析构回滚保持；不改变 FileReadPort 真正流式来源。 |

新增回归验证登记提交异常、同端点通知重入、最大截止时间的真实退出与捕获尾部、错误选择在预留边界拒绝、
SelectedOperation 独立字段期望/复用对象清理/读取往返、正文分块/NUL/空帧/紧预算、中文边界和二进制诊断、
文件物化失败保留租约并可重试，以及空/多块内存发布和旧 token 不撤销当前预留。
节点大目录回归另验证单项超块上限会整体拒绝且保留原已提交目录。

### 必要边界与没有采用的替换

- NodeExecutionClient 消费外部传入 target 与 metadata，两者的一致性检查是实际入口；
  与 B09 中“从同一个已命中的不可变广告构造 target 后再重复比较”不同。
- TaskTree/执行账本在阻塞授权后重查实例与期限，是新上下文的复核；没有以消除重复为由删去。
- ModelPackage 的符号/整数上限校验不是 JSON get 的等价工作；规范化与严格接纳也不是同一个职责。
- Model ELF 预检必须先于 dlopen 执行库构造；现有接口不提供相同前置诊断。
- JsonInput 的 SAX 预算预检在创建 DOM 前运行；accept 只能判语法，不能替代该容量决策。
- ExecutionCodec 的短 UTF-8 辅助没有 brpc 依赖；没有为了少几行给该目标追加 brpc。
  B06 在本来就依赖 brpc 的任务流层修复提前截断，保留 Codec 合法文本截断边界。
- 仅把清楚的路径前缀循环改成 mismatch、删转发私有函数等收益不足的候选没有凑入整改数量。
- Node 专项计划中的发现排序和混合准入失败聚合等功能问题，不属于已确认的接口直接复用，
  不能用本报告的整改结果将它们关闭。

### 补审验证

证据使用 `build/verification/third-party-reuse-20261023/followup/`。此次重新冻结当时工作区的生产源码和必要
未跟踪源文件，包含当时并行内存改动；它不等于宣称那项整改已经完整验收。生产 Release 从快照完成
185 步构建并链接三个程序。构建消费者时，逐项同步主区已经完成的请求/节点访问接口、资源配置与测试
夹具适配；只同步已核对的局部差异，未将快照整文件覆盖回主区。`checked-files.txt` 列出最终检查范围，
`verified-source.sha256` 固定对应源码，包括仅为对齐现行内存合同而同步的文件，不能把整份清单都算作本轮新增整改。

首轮两项静态维护问题在此阶段继续处理：HTTP 响应检查改为显式 `if/FAIL` 致命失败分支，使 LLVM 18
可以确定 optional 读取受到支配，保留原有断言含义和诊断；移除未使用捕获。投影的非法枚举注入保留，
仅在故意构造未知值的一行解释并豁免对应分析器。没有关闭全局告警或改写业务断言来规避验证。

补审还验证了文件物化失败后可合法继续使用原对象、接收器移后拒绝写入等 API 合同。分析器将这些
故障注入当成一般 use-after-move 的位置，仅按行说明意图并豁免对应检查，保留状态与计费断言；
可空值使用显式致命失败边界。TaskCoordinator 测试以具名回调值明确拥有及移交，不再借匿名临时组合推断所有权。

首次组合验证失败证据全部保留：

- `release-suites-attempt1.log`、`release-suites-attempt2.log` 和 `build-consumers.log` 记录旧测试接口、
  聚合选项及 M1 请求类型的编译缺口；这些阶段没有运行成功的套件。
- `release-suites-attempt3.log` 的 103 个 CTest 目标中，66 个通过、14 个失败、23 个跳过。
  HTTP 夹具保留自己的接收回调导致等待，执行超过五分钟后终止该快照测试进程；不计为通过。
  DirectDelivery 的两例分别是缺少明确冷热预算及未等待独立观察者；另有新进程资源配置、已过时的
  内存额度断言和错误校验顺序。逐项按当前合同核对后才同步既有适配，不以旧失败推断当前生产缺陷。
- `direct-delivery-regression.log` 中整个目标 30/30 用例复验通过；`http-regression.log` 中整个 HTTP
  目标复验通过，11.42 秒。原 ChildCalls 整目标超时仍保留；隔离旧用例 22ms 退出，仅旧额度断言失败，
  不能据原超时声称已稳定复现生产死锁。
- `tidy-production.log`、`tidy-corrections.log`、`tidy-regressions.log` 和 HTTP 前两次静态日志记录首次阻断。
  FileStore 的可空保留期改为先取得轻量值、确认后取时刻再采钟，保留 pendingDelete 不采钟及原同步范围；
  子调用收尾异常继续原清理流程并留下告警。只写 has_value/value 不能解决跨调用的别名分析，实际复查后才关闭。

最终消费者和静态结果在本阶段新日志中记录。依赖边界检查 `dependencies.log` **未通过**：
当前冻结组合中 `dcp_storage/dcp_payload` 新增 SQLite 依赖，以及插件 API 头归属与 Model 私有头依赖尚未
通过仓库职责规则。本轮没有新增这些目标边，也没有为绿灯放宽规则；此结果交回并行持久化/内存整改，
不能沿用首轮依赖检查通过的结论。缺少 `DCP_TEST_CGROUP_ROOT` 的受限进程场景必须记录跳过，不能算作验收通过。

| 最终验证命令与范围 | 实际结果 |
|---|---|
| 快照 `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 bash scripts/build.sh release`；后续 `run_tests.py` 按所选消费者重编 | 三个正式程序从 185 步构建成功；最终另完成 34 步相关生产/消费者增量编译，`release-build.log`、`release-suites.log`。 |
| 主区 `unshare --user --map-current-user --net --keep-caps bash build/verification/third-party-reuse-20261023/followup/run-suites.sh` | 正式 `run_tests.py release` 选择七套件，103 个目标中 **80 个通过、23 个跳过、0 个失败**，40.17 秒；包括此前 ChildCalls 整目标。CTest 的“100%”包含跳过，不能写成 103/103 实际运行通过。Model CLI/进程目标内的受限场景也未完整覆盖。 |
| 快照 `python3 scripts/verify.py tidy --mode release`，19 个生产编译单元巡检及修正复查 | 首次两项阻断后，FileStore 完整复查通过（`tidy-filestore-final.log`），ChildCallSession 完整复查通过（`tidy-final-closures.log`）；其他 17 单元未报告阻断。FastAcoustic 的两个编译消费者均被分析。提示级诊断保留。 |
| 相同 tidy 入口，9 个回归测试单元巡检及 2 单元修正复查 | 首次 PayloadTest/TaskCoordinatorTest 共 14 项阻断，修正后两个完整编译单元复查通过（`tidy-regressions-final.log`）；其余 7 单元未报告阻断。 |
| 相同 tidy 入口，首轮两项测试维护问题 | HTTP 完整复查通过（`tidy-http-guards.log`），RuntimeDb 完整复查通过（`tidy-final-closures.log`）。 |
| 快照 `xargs -a ../checked-files.txt python3 scripts/verify.py format` | 显式 48 个手写 C++ 文件通过，`format-final.log`。清单包含同步的既有测试适配，不代表新增 48 项整改。 |
| 快照 `sha256sum -c ../verified-source.sha256`；限定改动 `git diff --check` | 49 项摘要通过（含一份 Python 测试脚本），`source-check.log`；限定差异检查通过。交付前另比较清单中全部生产源码，均与主区逐字节一致。 |
| 快照 `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | **未通过**；具体依赖与职责问题见上述 `dependencies.log`，没有放宽检查。 |

本阶段未重跑 Debug 全套、脚本全套、Sanitizer 或 ARM 实机，未提交、部署或发布。B01～B16 的代码整改已落地，
上述消费者给出当前组合的已运行证据；依赖规则与受限进程环境两项仍使整库完整验收不能标记为全部通过。

## 全仓再次审查：逐文件补盲与完整行为复核

### 本次范围和证据方法

本阶段直接审查当前主工作区，不再用前两轮独立快照代表当前实现。证据目录为
`build/verification/reuse-full-audit-20261023/`；开始状态和补丁为 `baseline-status.txt`、`baseline.patch`。
继续保留并行的节点、执行和内存/持久化整改，只将下表实际补丁归为本阶段新增。

`inventory.py` 从 Git 已跟踪及非忽略新增文件生成清单，当前包含 546 项文本：生产目录 251、测试 157、
工具 51、配置/交付/示例 33、外部数值原核文本 54。清单本身只证明文件范围，不能冒充阅读证据。
生产 C++、头文件和 Proto 分别记录在 `infra-coverage.json`、`platform-coverage.json`、
`plugins-coverage.json`，合计 **219/219**，没有缺项或重复归属。`check-coverage.py` 逐项比对 SHA，
发现执行期间变化后重新阅读对应实现及调用者，再更新记录，不能只重算指纹。
工具/配置记录在 `tooling-coverage.json`；测试、构建说明和示例补充记录分别归入同目录的覆盖清单。
测试文件区分全文阅读和消费者重点断言映射；数据文件区分完整解析核验和人工逐行阅读。

原核 54 项覆盖其库调用、分配、容器与并发接入边界；没有重新证明 Bellhop 科学公式。
Conan 缓存中的第三方完整源码、生成 Proto、预编译镜像归档及历史整改文档不计作手写生产源码逐行审计。
读取已引用依赖源码只用于确认本次复用合同，不声称完成这些依赖的全面安全审计。

### 新发现与整改

下表同时列出复用漏项及本轮确认的完整行为缺口，避免把“库不能管理整个生命周期”当成保留局部重复的理由。
没有增加新依赖、转发包装层或为假想扩展增加状态。

| 编号 | 原问题与源码证据 | 最终整改及验证行为 |
|---|---|---|
| C01 | `ExecutorResultPolicy.cpp` 先按字节截短消息，后续 Codec 无法恢复被切开的中文 | 直接复用既有 `butil::TruncateUTF8ToByteSize`；短文本原样并压紧容量，diagnostics 仍按 bytes。Runtime 回归覆盖成功/失败中文与二进制诊断。 |
| C02 | `PluginMemory.h` 的集合先计全部元素槽位，再将每项固定结构重复计入 | 集合复用单实例估算时只补槽位以外容量，保持饱和溢出；合同测试独立验证空、capacity 大于 size、嵌套字符串容量。 |
| C03 | `FileStore.cpp`、`CombinedTaskRpc.cpp` 四处 `{}` 与现有 printf 风格日志接口不符 | 使用 `%s`/`%d`，保留日志 API 及异常/结果分支，不创建测试专用全局日志设施。 |
| C04 | `TaskStream.cpp` 完整接收与领取完成权分两次加锁，取消可先交付 Cancelled，随后成功观察与 ACK | 在原接收同步边界内形成完整结果并领取完成权；取消先赢则不观察、不 ACK；回调仍在锁外，真正尾部不变。观察器重入取消、并发竞争及固定 latch 副本均验证。 |
| C05 | `Endpoint.cpp` 的纯语法域名校验接纳标签首尾 `-` | 在既有边界拒绝，无 DNS 解析或新 IDN 策略；Endpoint 与线上广告 Codec 两级消费者回归。 |
| C06 | `PluginCatalog.cpp` 准备容器已有同发布桶时仍先深拷贝原路由桶 | 先查准备容器，缺失才复制；沿用原冻结广告、准确实例及提交事务，不增加缓存。 |
| C07 | `JobRegistry.cpp` 的内存结果仍包装 FileReadPort，经临时 vector 搬运 | 内存直接复用 `Payload::MemoryBytes()` 与既有 `Publish(string_view, expectedToken)`；冷结果保留流式接口。空、NUL、多块热结果和跨 Store 冷结果保持原字节。 |
| C08 | `JobExecutor.cpp` 转发入口与私有实际接纳入口重复校验开始/完成/取消数据 | 删除转发层同义复核；真实接纳边界的校验及异常行为保留，调用者均已核对。 |
| C09 | `RuntimeDb.cpp` 专用 TransactionRollback 只实现作用域回滚及成功取消 | 直接使用已有 `butil::MakeScopeGuard`，commit 后 dismiss，事务错误和锁内回滚保持。 |
| C10 | `ControlRuntime::ConfigureProjection` 重新装配通知时覆盖构造回调，漏调旧会话 `DiscardReport` | 恢复准确会话暂存报告清理并继续 RetireNode。真实装配回归验证半报告、同端点换 UUID 后立即归还预算及新报告成功。 |
| C11 | `PluginExecutionContext.cpp` 惰性结果消费接管 outcome 后，消费错误可能丢失子执行仍可能继续的事实 | 移交前保存该事实，自定义消费失败取 OR，异常失败同样保留；六组合回归故意移动并覆盖槽位，独立验证错误、诊断、外部码及继续事实。 |
| C12 | `bhc_interface.cpp` 两构造入口在后续 new/Default 失败时，先前 raw new 对象没有构造失败清理 | 九个局部 `unique_ptr` 在完成初始化前持有资源，成功后交回既有字段/析构；不改变公开布局、数值公式和初始化顺序。逐分配序号故障测试隔离为独立目标，ASan/UBSan/LSan 验证。 |
| C13 | `process_control.py` 的“本机”展示分支只把 endpoint 原值写回，没有标记；空身份还可能错误匹配 | 复用已有准确实例身份，加“（本机）”标记；要求非空 UUID，缺失/空值不标记，不修改原始投影。保留原四个断言并新增缺失身份回归。 |
| C14 | 两个包测试直接调用 Python 3.11 才增加的 `hashlib.file_digest`，超出项目 3.10 基线 | 复用已有 `component_manager.hash_file` 分块摘要；systemd 容器外入口局部导入，保持容器内独立运行。没有删除已经安全回移到 3.10.12 的 tarfile filter。 |
| C15 | CI 普通调用测试入口，没有准备真实进程测试所需委派根 | 两处 CI 测试直接复用既有 `run_cgroup_tests.py`，UUID 独占根、普通用户执行及退出清理；本地同入口实际验证，未声称已运行 GitHub 托管 CI。 |
| C16 | `scripts/build.sh` 在 pipefail 下用 grep 读取旧缓存测试键，缺键会提前退出，不能走原重建分支 | 使用单次 sed 提取，缺键保留空值进入既有重建流程；隔离夹具验证缺键/OFF 重建、ON 保留，不触碰用户构建缓存。 |
| C17 | control/execution 角色样例缺少当前必填 H/M，照样例无法通过启动前配置检查 | 补根模板同样的显式 H=2 GiB、M=1 GiB；两份均以正式程序 `--check_config` 校验，不改加载器默认。 |
| C18 | `build_base_image.sh` 重写 docker save/gzip，旧文件覆盖、失败留半档 | 直接复用已有 `docker/scripts/package.sh` 原子归档；新增可选 `--output`，昂贵构建前拒绝占用，最终仍防竞争。独立夹具验证构建/保存失败及两阶段目标竞争。 |
| C19 | Compose 没有给正式前台资源启动器提供 cgroup 命名空间及独占委派路径 | 两服务显式 host cgroup namespace、各自必填的独占可写子树绑定，禁止自动建宿主目录；复用正式 resource_control，不用 privileged 或整棵可写 cgroup 挂载。Compose config 及真实容器内核探针通过。 |
| C20 | `DirectDeliveryNode.h` 手写 TaskReport 逐字段比较，`HttpClient.cpp` 重复私有 Channel 固定重试设置 | 直接复用合同 `operator!=`；删除 Controller 两项同值设置。继续保留动态期限和测试专用的分段/背压 socket 夹具。 |
| C21 | `test/platform/CMakeLists.txt` 给不解析 TIMEOUT 的 dcp_add_gtest 传参，HTTP Server 测试 90 秒未生效 | 直接使用仓库既有 `set_tests_properties(... TIMEOUT 90)`，不扩展包装解析器；最终以 CTest JSON 的真实属性验收。 |
| C22 | 根 README/Postman 示例安装父目录与实际安装根混淆、Model 启动说明及 cgroup 前置过时，两集合保留“全部 close”描述 | 同步实际安装根、原生 Model 参数、既有开发/测试资源启动入口和 manual 委派参数，并删旧描述。两集合完整解析/变量归一对比、11 请求及所有合法正文核验，未声称桌面 Runner 实测。 |
| C23 | `JobExecutorTest` 在 start 内的 promise 返回后立即检查回调返回后才扣除的排队字节，偶发观察 700 而非 600 | 明确两阶段时序，有界等待真正扣账，仍精确断言 600 且保留其他任务可前进、不空转及停止排空断言；不修改生产代码或扩大 CTest 超时。 |

Python 接口版本依据为 [hashlib 3.11 文档](https://docs.python.org/3.11/library/hashlib.html)和
[tarfile 3.10 文档](https://docs.python.org/3.10/library/tarfile.html)；只修正超出既有基线的直接调用，
没有声称本轮在 Python 3.10 解释器上实际运行过。

`AGENTS.md` 中 512 MiB 框架/64 MiB HTTP 上限与 HEAD 代码及现行文档的 4 MiB 策略冲突。
用户在本轮明确选择保留现行 4 MiB，已同步规范；没有改变请求接纳范围或将两种边界混为同一个职责。

### 复核后保留的实现

- HTTP 渐进接收仍须维护应用总量、绝对期限、完整正文和实际发送尾部；框架普通消息上限无法代替它们。
- Stream 完成通知与实际收尾、插件实际退出、登记租约及预算分别有所有权，不以一个通用回调/线程池代替。
- PluginDirectory 撤路由后仍保留冻结广告用于 UUID 不可换描述及同端点换代隔离；对应预算保留有真实对象依据，
  不机械在 Remove/Expire/Clear 中提前归还。换代中尚存 reservation 持有旧份预算。
- 节点发现排序、混合准入失败聚合、锁外销毁及精确 token 等并行整改已回读，不能重复归为本轮成果。
- ScopeExit 测试辅助对未排空/清理异常执行断言和 abort，不是普通 scope guard 的同义实现。
- 独立外部 C++ 消费者不链接 DCP/brpc，不为替换少量端序代码添加运行时依赖；Python 示例已用 struct 标准库。
- 两份可直接导入的 Postman 集合维持固定本机版/变量版用途；通过完整归一校对防漂移，不增加 eval 或脚本转发层。

### 证据纠正和验证边界

前一阶段“全部生产清单与主区逐字节一致”曾依赖跨 PowerShell 的 shell 变量循环；该写法会被外层展开为空，
不能支持那条全量一致性结论。快照内 `sha256sum -c` 和快照测试本身仍有效，但不自动证明主区全匹配。
本阶段使用实际 Python 文件枚举、读取和比对非空清单，分别保留覆盖、SHA 漂移及测试前后版本差异。

固定竞态证据仅在独立 TaskStream 副本安装 latch：旧实现得到 Cancelled 同时 received=1，合同断言失败；
整改后同一时序得到 Succeeded、received=1，通过。生产无测试 hook；见 `receipt-race-results.json`、
`receipt-race-before.log`、`receipt-race-after.log` 和复现脚本。

| 本阶段实际命令与范围 | 结果与证据 |
|---|---|
| 主区 `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 bash scripts/build.sh release` 及正式测试入口消费者增量构建 | 三个正式程序完成构建；先后 41、54、15 步增量记录在 `build-release.log`、`build-release-final.log`、`build-release-complete.log`，不把这些相加当作独立源码数。 |
| 真实独占 cgroup、ss 用户、仅 loopback 网络命名空间，正式 `run_tests.py release --suite all --xml -- --parallel 1` | **119/122 通过、3 项超时、0 个 CTest 目标跳过**，681.27 秒；`tests-all-release-complete.log`。含正式打包/安装/启停、声学三拓扑及跨进程场景，不能写成单次全绿。 |
| 同样隔离和正式入口，仅选 build_delivery/offline_bootstrap/package_install 三项，保留原 TIMEOUT | **3/3 通过**，分别 37.01/29.19/23.05 秒，总计 89.26 秒；`scripts-timeout-recheck.log`。没有改超时或放宽断言。先前独立 -v 探针也分别 32/32、17/17 通过；资源争用仅是可能因素，不据此声称证明了超时根因。 |
| 最后头/辅助及并行执行服务变化后，正式入口重建七模块全部消费者 | 104 个目标中 **103 通过、1 个测试时序失败**，113.50 秒；`tests-cpp-consumers-complete.log`。该失败是 C23，生产无变更；其余目标结果仍有效。 |
| C23 修正后正式 `run_tests.py release --regex '^dcp_platform_job_executor_test$' -- --parallel 1 --repeat until-fail:50` | 同一完整目标的 14 用例连续 **50 轮通过**，总计 4.94 秒；`job-executor-repeat.log`。不据定向复验改写上一行整套原结果。 |
| GCC address/undefined、detect_leaks=1；声学核心/独立构造分配失败/执行器 | **3/3 通过**，66.70 秒；`fastaf-isolated-asan-tests.log`。逐分配序号覆盖两构造入口，未声称插桩 Eigen 内部所有 malloc 故障。 |
| 相同 Sanitizer；TaskStream/DirectDelivery/ChildCalls 完整目标，仅 loopback | **3/3 通过**，11.11 秒；`risk-asan-result.json`、`risk-asan-tests.log`。只复用既有精确 brpc LSan 抑制，没有新增抑制。最后 C20 纯测试辅助复用另由 Release 消费者覆盖。 |
| 正式 `verify.py tidy --mode release`，11 个生产编译单元；插件消息两个消费者及独立分配故障测试 | 已通过；`tidy-transport-infra.log`、`tidy-platform.log`、`tidy-application-plugins.log`、`plugins-tidy.log`、`fastaf-allocation-tidy.log`。并行后继续变化的 PluginCatalog 在最终测试静态组另复验。不是全仓 tidy 清零。 |
| 最终新增回归完整 TU：PluginContract/TaskStream/Endpoint/ExecutionCodec，以及 ControlRuntime/JobRegistry/JobExecutor/PluginCatalog | 两组各四项通过；`tidy-tests-infra-complete.log`、`tidy-tests-platform-complete.log`。没有只检查新增行或关闭测试文件规则，提示级诊断保留。 |
| 最终子调用与测试辅助完整 TU：ChildCallsTest/PluginTaskDeliveryTest/HttpClient | 三项通过；`tidy-tests-plugins-complete.log`，包含 C11/C20 最终消费者；没有新增抑制或跳过整个测试文件。 |
| 正式 `verify.py format --all`；49 个 Python AST、17 个 Shell `bash -n`；工作区 `git diff --check` | 全部通过；`format-delivery.log`、`final-delivery-check.log`。外部冻结原核不做全库格式重排。 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 当前真实生产禁链、核心源码、实际头依赖、独立测试链接与动态库检查通过；`dependencies-complete.log`。前阶段失败已由所属整改闭合，不沿用旧快照成功冒充当前结果。 |
| 正式 `dcp_platform --check_config --config=config/platform/{control,execution}.yaml`；CTest JSON | 两角色均 exit 0；HTTP Server 测试真实 TIMEOUT=90，目录 122 项；`final-delivery-check.log`、`final-version-check.json`。 |
| 原有 cache 提取与基础镜像归档独立夹具 | 各一个专题通过；`build-cache-regression.log`、`base-image-archive-regression.log`。归档失败/旧档/竞争断言保留，没有实际构建大型镜像或覆盖已有归档。 |
| `docker compose config --quiet`；既有基础镜像内运行正式 resource_control 及核对内核文件 | 通过；`compose-config.log`、`docker-cgroup-probe-with-python.log`。只挂本次 UUID 独占委派子树、无网络/privileged，验证先入组和 H/swap/OOM 组，退出清理仅本次容器/子树。不代表两正式业务镜像已重建验收。 |
| 两 Postman 集合完整解析/归一比较、脚本 Node 语法、fixture 对比 | 两集合各 11 请求一致，所有合法正文与正式 Request 值相等，普通与显式 close 计算校验脚本一致；`example-collections-check.log`、`examples-review.log`。 |
| Python 独立枚举和所有逐文件记录摘要校验 | 546 项范围均有实际审查记录；生产 219 项无缺项/重复；560 条阅读/参考记录 SHA 均一致。`inventory-coverage-check.json`、`coverage-check.json`、`all-record-hashes-check.json`；测试前后变化单列，不以空 shell 循环证明。 |

初次 121 项全套为 118 通过/3 失败，保留 `tests-all-release.log`：其中两个脚本超时，
另一个是旧二进制对异步投影 ready 的立即断言。该断言在并行所属整改中补为有界等待，重新构建后，
本阶段全 122 项及末轮消费者中的 EndToEnd 均通过；不把这项修正归为本轮新增生产成果。
原核首次分配探针未成对覆盖 nothrow 形式、探针与原死亡测试混放导致的静态阻断，
分别保留在 `fastaf-asan-tests.log`、`fastaf-test-tidy-final.log`，修正配对并隔离独立目标后才记最终成功。

`final-version-check.json` 将全 122 项启动前后的变化逐项列出。随后七模块 104 项消费者已使用这些生产及辅助变化；
该末轮启动以后，清单内只有 C23 的 `JobExecutorTest.cpp` 改变，对应完整目标已重新编译并连续复验 50 轮。
交付时生产 219 项及全部阅读记录均与最终覆盖 SHA 一致，不把其他聊天旧二进制的结果算作当前源码验收。

本轮已确认的复用遗漏和完整行为缺口按 C01～C23 落地；当前列明范围内没有待处理的确定复用漏项。
这不是任意缺陷绝不存在的证明。仍保留以下实际边界：

- 测试 PortUtils 的临时绑定后释放仍有跨进程端口竞争窗口；没有稳定复现失败，本轮未为此重写所有夹具。
- 跨 FileStore 的同文件系统磁盘硬边界是并行留存整改已记录的独立问题，单 Store 容量不能冒充全盘配额。
- 未跑本轮完整 Debug、全仓 tidy、Python 3.10 实机、ARM、真实断电/介质 fsync 故障、Postman 桌面 Runner，
  也未重建正式 Docker 业务镜像、实际运行 GitHub 托管 CI 或 systemd PID 1 容器验收。
- 外部 Global C++ 桥按源码核对，本轮没有重编其完整工程；正式 DCP HTTP 消费者的通过不替代该外部工程验收。

未提交、部署或发布；没有回退/清理无关工作区改动。最后仅测试同步和文档变化时，复验受影响目标，
不重复已经有同源证据且不受影响的其他测试。

### 后续用户授权提交的组合校验

用户随后明确要求 `commit`，提交范围为已共同验收且有接口依赖的复用、内存/留存、节点及执行整改组合，
不含忽略的构建日志和临时验证目录。提交前重读并刷新两条晚到差异：NodeExecutionService 补齐直接依赖
`<algorithm>`，execution 状态目标显式公开传播 `dcp::memory`；没有新增业务行为。
正式入口重新构建并复验 service/plugin_directory/plugin_release_catalog **3/3 通过**，2.37 秒，
见 `commit-consumers.log`。全部 560 条阅读记录指纹及差异空白检查通过；此前各轮全套结果保持原记录，
没有把本次定向复验改写成新一轮全仓通过。
