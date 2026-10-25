# DCP 已引入三方库复用审查与整改（2026-10-25）

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

## 范围、基线与判断方法

本轮对应“挨个模块审查可由当前三方库配置或既有接口替代的重复实现，并整改”。基线为
`a88fe35d`，`VERSION=1.6.1`，开始时工作区干净。结论依据本轮源码和实际 Conan 包，历史审查报告不作为完成证据。

审查按 `cmake/DcpModules.cmake` 的业务/目标边界展开：contracts、transport、infra 各子模块、
Platform 七模块、插件框架六模块、两个具体插件及 fastaf 维护副本；补查 CMake/Conan、脚本、数据库、示例和测试辅助。
重点追踪解析/编码、资源释放、配置、队列、连接与重试，不把领域状态或所有权协议误判为通用库功能。
外部科学公式仅核对是否存在可直接替代接口，不据此宣称全量数学正确性审计。

- 目标：删除明确重复的算法、转发释放器和信号处理，复用已声明能力，补足真实行为验证。
- 非目标：升级 C++/依赖、改协议编号/HTTP 路由/数据库格式、重写调度、修改求解公式、部署或发布。
- 接纳条件：指出原实现、原生能力、保留的行为和必要差异；不能仅凭名字相似就替换。
- 对允许截断的说明文本，可统一已有库策略并明确边缘差异；对身份、输入接纳、字节正文与生命周期，保留其实际合同。

当前依赖为 brpc 1.18.0、protobuf 6.33.5、gflags 2.2.2、yaml-cpp 0.8.0、
nlohmann/json 3.12.0、spdlog 1.14.0、SQLite 3.45.0、OpenSSL 3.0.14、stduuid 1.2.3、
Eigen 3.3.8、zlib 1.3.2、LevelDB 1.23，测试 GTest 1.14.0；Abseil 是固定的传递依赖。
本轮不新增包或运行时依赖。

## 已实施整改

### R1：Platform 与插件入口复用 brpc 的 SIGTERM 配置

位置：[PlatformMain.cpp](../../src/platform/application/PlatformMain.cpp)、
[PluginProcessMain.cpp](../../src/plugins/framework/application/PluginProcessMain.cpp)，以及对应 PlatformTimingMain 测试宿主。

原实现用 `std::signal(SIGTERM, ... AskToQuit())` 手工转接。当前 brpc 的 `AskToQuit()` 实际调用
`raise(SIGINT)`，而 SIGINT 处理器到首次 `IsAskedToQuit()` 才安装。启动阶段收到 SIGTERM 存在直接终止窗口。

现在启用 `brpc::FLAGS_graceful_quit_on_sigterm`，并在原入口、配置读取或宿主装配之前调用
`IsAskedToQuit()` 安装原生信号处理器。运行状态、组件停止次序、真实排空和失败退出仍由原 PlatformApp/PluginHostApp 管理。
没有新建信号包装器或状态。

验证：新增 `PluginProcessDeathTest.SigtermDuringCreationPreservesQuitRequestAndCompletesRollback`，
在独立子进程、正式 RunPluginProcess 的 creator 中发送 SIGTERM，验证保留退出事实且完整回滚。
另以正式 `dcp_platform --check_config --config=<FIFO>` 阻塞在读取配置的阶段发送 SIGTERM，补入配置后返回 0；
该探针不启动网络服务，不需要 cgroup。运行期正式进程系统验证的缺口见末节。

### R2：RuntimeDb 直接使用 SQLite 释放和错误接口

位置：[RuntimeDb.cpp](../../src/platform/projection/RuntimeDb.cpp)。

- 原 `StatementDeleter` 只调用 `sqlite3_finalize`；现在由 `unique_ptr` 直接绑定该函数，删除一次性转发类型。
- 原 Execute/Begin/Commit 三处要求 `sqlite3_exec` 分配独立错误字符串，然后逐处 `sqlite3_free`；
  现在不请求额外字符串，失败时在同一连接锁内直接读取 `sqlite3_errmsg`。
- 日志宏同步格式化，借用诊断不逃逸到异步 sink；原返回码、BUSY/LOCKED 分类、降级和事务回滚不变。

没有建立通用数据库包装层。复用现有 RuntimeDb 锁争用、事务失败、回滚和后续恢复测试。
接口依据：[SQLite exec](https://www.sqlite.org/c3ref/exec.html)、[SQLite 错误信息生命周期](https://www.sqlite.org/c3ref/errcode.html)。

### R3：子任务准备作用域复用 butil::MakeScopeGuard

位置：[TaskCoordinator.cpp](../../src/platform/task/TaskCoordinator.cpp) 的 `PrepareChildTaskRecord`。

原函数局部 `Preparation` 类只负责准备计数 +1/-1 和通知。现在锁内完成准入和递增，使用现有
`butil::MakeScopeGuard` 持有同一个 Impl 的 shared_ptr，在退出作用域时锁内归还计数并通知。
当前库的构造不抛出且不分配；守卫声明位置、后续内部锁析构顺序以及 Impl 保活不变。

新增 `RejectedChildPreparationsReturnRecordCreditAndDoNotPreventDrain`：容量为两个记录，
连续三次在守卫建立后被拒绝，仍能准备合法孩子；根/子释放后 `WaitDrained(0ms)` 成功。
这验证早退与正常退出的信用归还，而非只检查替换后的类名或代码形状。

### R4：声学报告字符串编码复用 nlohmann/json

位置：[ray_region_analyzer.cpp](../../resources/fastaf/src/convergence/ray_region_analyzer.cpp) 的 `json_escape`。

原实现只处理引号、反斜线与少数常见控制字符，其余 U+0000～U+001F 原样写出，能形成非法 JSON。
现在调用 `nlohmann::json(text).dump(..., error_handler_t::replace)`，取出已有外层引号内的编码文本，
供三种现有报告写出点复用。合法中文和其他 UTF-8 保持；全部控制字符由库转义；非法 UTF-8 明确替为 U+FFFD。
这是非法字符串输出修复，不宣称旧非法字节逐字节不变。[库接口说明](https://json.nlohmann.me/api/basic_json/dump/)

三个 writer 的字段顺序、`fixed/setprecision(8)`、数值/布尔写出、声学计算和 BTL1 不变。
没有将整份报告换成 DOM 后重序列化。外部维护副本的 README 已补修改记录。

新增三项报告回归，覆盖全部 32 个控制字符、中文、引号/反斜线、嵌套与派生诊断、非法 UTF-8、
精确字段前缀及八位小数。该 cpp 属于正式 core 编译闭包，但报告事件不是当前 calculate TL 主路径；
不扩大为全部报告非有限数值处理或数学验收。

### R5：有限说明文本复用 butil UTF-8 截断策略

位置：[ExecutionCodec.cpp](../../src/transport/ExecutionCodec.cpp) 的 `LimitMessage`。

原循环自行回退 continuation bytes。现在对超过 4096 字节的 `message` 调用
`butil::TruncateUTF8ToByteSize`，与现有 TaskStream 的说明截断策略一致；保留未超限的直接返回和原成功/失败调用点。
通信目标显式声明 PRIVATE brpc 依赖，不把传输库带入 contracts 值目标。

这项不是所有输入逐字节等价：库在截断边界会舍去非法字节或 U+FDD0 等 Unicode 非字符，
后者本身可有合法 UTF-8 编码，并非 Unicode 要求一律删除。[Unicode 官方说明](https://www.unicode.org/faq/private_use.html)
本轮接受这一差异的理由是 `message` 为允许截断的有限说明，TaskStream 已采用同一策略，
没有原始消息字节保真合同；`diagnostics` 是独立 bytes 字段，保持原字节截断规则。

这不是全局文本清洗：未超限/正好上限的文本不变；超限消息内部的非字符也不删除。
回归明确覆盖普通多字节边界、非字符在边界/内部及未超限时的差别、成功/失败元数据和二进制 diagnostics。

## 逐模块结论

下表中的“保留”指本轮没有发现既等价又有实际收益的替换，并不表示该模块没有其他缺陷。

| 模块及主要入口 | 已复用的能力 | 本轮结论与不可机械替换的部分 |
|---|---|---|
| contracts：PluginContract/PluginVersion/Registration/ExecutionOutcome | STL 值、容器和明确枚举转换 | 保留语义版本扩展语法、发布唯一性、实际回执；现有依赖无匹配的 SemVer 接口，不能为小写字符循环引入传输依赖 |
| contracts/protocol | protobuf 生成器、字段访问/枚举合法性 | 线上值到领域值的显式成员映射与边界校验必须保留，不能按枚举数字强转 |
| transport：ExecutionCodec | protobuf 生成字段、公共领域校验 | R5；元数据字节限额和关联检查仍归适配边界 |
| transport：TaskStream | IOBuf 零拷贝输入/输出、append_user_data、StreamWrite/StreamWait、NewCallback | 已使用框架缓冲/背压；DCP 完整交付 ACK、取消、捕获尾部和 deadline 不等于 StreamClose 或 idle_timeout |
| transport：TaskInvocationClient | Channel、CallId 取消、固定描述符和公共流 | 领取丢响应只查询原任务；不能改为透明 max_retry 导致重复执行；许可必须覆盖 Controller/Channel/回调析构 |
| infra/config：YamlReader | YAML::LoadFile/as/Clone | 点路径查询、缺失与显式 null、中文错误是项目合同，不能用 as(default) 吞掉类型错误 |
| infra/log：LogConfig | spdlog rotating_file_sink、等级过滤、flush_every | 已复用轮转/刷新；from_str 允许额外级别和别名，仍需 allowlist，不能简单替换当前清晰映射 |
| infra/identity：Uuid | stduuid 随机生成和字符串输出 | 保留严格小写 v4 规范；宽松 from_string 接受其他形态，往返格式化又增加分配 |
| infra/crypto：Sha256 | OpenSSL EVP digest | 无自写 SHA；buf2hexstr_ex 输出大写，还要额外转换才能满足小写摘要，简短 hex 输出保留 |
| infra/net：Endpoint | inet_pton | 固定/发布端点、禁 NUL、通配/DNS/CIDR 政策仍须应用校验；butil 地址解析不是相同接纳集 |
| infra/file、process | FD RAII、系统 /proc 接口 | 当前依赖无等价的目录 FD 所有权、进程启动 tick 和 comm 边界接口 |
| infra/memory | RAII、系统 cgroup 边界 | M/H、保护额度、预算移动/拆分与真实缓冲寿命不等于 brpc max_body_size 或 RSS |
| infra/storage：FileStore | SQLite WAL/EXTRA/busy_timeout、事务、完整性检查 | 原子文件发布、目录锁、inode 校验、读取租约和物理回收不能由 SQLite 或普通 filesystem 删除替代 |
| infra/payload：Payload/Receiver | FileStore、统一 MemoryBudget | 完整长度接收、Spill 失败保留正文、内存/文件交接是业务所有权；IOBuf 不负责这些合同 |
| platform/application | brpc Server 注册/Start/Stop/Join | R1；多组件启动回滚与真实排空仍由应用装配，单个 Server::RunUntilAskedToQuit 不等价 |
| platform/api：HttpRoute/HttpServer/HttpGateway | brpc 原始 URL/渐进读取、IOBuf、nlohmann dump | 入口组接纳、绝对接收期限、共享正文预算、允许媒体类型和 HTTP 状态映射保留；框架并发限制不覆盖 DCP 正文处理尾部 |
| platform/job：Service/Executor/Registry/Table | bthread ExecutionQueue、ScopeGuard | 数量+字节双预算、请求关闭、结果领取和锁外停止观察不是库队列/单次 RPC timeout 的重复 |
| platform/task：Tree/Coordinator/Publication/Client/RPC | ScopeGuard、原生 Channel 分组、ClosureGuard | R3；冻结发布、父子期限、准备信用和按准确实例退役保留 |
| platform/node：Directory/Session/ControlClient/Probe | protobuf TagSize/MessageSize/ByteSizeLong、生成 stub | 报告分块已用原生大小计算；租约、序号、登记恢复和节点实例隔离不是普通连接重试/负载均衡 |
| platform/execution：Catalog/Directory/Admission/Service/RPC | brpc 连接池/connection_group、ClosureGuard | 已禁透明重试/备用请求；授权、结果确认和真实退出是不同事实，插件会话信用须自己管理 |
| platform/projection：RuntimeDb/NodeProjection | SQLite WAL、约束/外键、UPSERT、reset、busy timeout | R2；快照合并、ready 和失败恢复仍是投影业务 |
| plugins/framework/api | 已有 CallImpl、值结果、唯一 Execute 接口 | 单次与集合已复用；没有需要再添加的 Adapter/Manager |
| plugins/framework/application | brpc、gflags、SQLite 身份查询、原生动态库边界 | R1；静态身份/有效配置与宿主装配保留 |
| plugins/framework/execution | 统一 ExecutionRuntime、已有 Activity/Admission/Drain | 本地计算额度、等待子调用后同栈恢复、算法真实退出尾部不等价于 RPC max_concurrency |
| plugins/framework/registration | 生成 stub、Channel 配置 | Begin/Commit、票据恢复、准确会话注销必须保留；不能用 max_retry 隐藏状态转换 |
| plugins/framework/delivery | ClosureGuard、公共 codec/TaskStream | Claim/Query/Report 与确认恢复不是重复请求发送，保留其状态机 |
| plugins/framework/input | nlohmann SAX/DOM、公共 SHA256 | SAX 的深度/DOM 预算/取消检查无等价 parse 开关；快照原子文件、TTL/磁盘上限不是 spdlog sink |
| plugins/model | JSON parse/accept、dlopen/dlsym/strnlen、SQLite | JSON 无需 DOM 的校验已用 accept；路径归属、NUL、数值范围、ELF 与 ABI 输出释放是模型边界 |
| plugins/FastAcoustic | butil 小端接口、原核常驻 ThreadPool | BTL1 布局、发布容量、结果大小与科学合法性是具体业务，保留 |
| resources/fastaf | Eigen、nlohmann、现有线程组 | R4；LinSpaced 的单元素与浮点运算次序未证明等价，不改 linspace；插值/物理公式不机械矩阵化 |
| cmake/conan | CMakeDeps/Toolchain、GET_RUNTIME_DEPENDENCIES、原生 RPATH/安装、protoc 目标 | Proto 唯一生成登记、模块职责和 brpc 固定 HTTP 修复有独立职责；不重造依赖封装 |
| scripts/build、deploy、CI | json/hashlib/tarfile/struct/sqlite3；配置交给正式程序 | 安装事务、组件归属、进程身份、原始 console 字节流和安全路径不是通用库默认配置 |
| resources/db | SQLite 唯一键、CHECK、UPSERT、冲突触发器 | 已下沉静态约束；运行时目录权威不能改由运维库调度 |
| examples、test/support | http.client/json/struct、brpc HttpClient、正式 codec/TaskStream/接收器 | 外部 Global 示例不链接 brpc，不能为少量小端解码额外引入库；测试收尾异常政策不能套普通闭包守卫 |

## 明确不采用的表面替换

1. HTTP 的 `Trim` 只去除 SP/HTAB；butil 的 ASCII whitespace 集合更宽，指定字符 TrimString 又产生字符串副本，
   不能在 Content-Length 路径无收益扩大接纳集。
2. brpc idle timeout 是“无数据期间”计时，不能替代持续接收时仍生效的绝对业务期限。
3. brpc 的通用负载均衡/重试不拥有 DCP 的冻结发布、准确实例、登记票据或实际算法退出事实。
4. spdlog 日志与监督器 console 字节流职责不同；后者保留无换行二进制片段、严格文件限额及路径检查。
5. SQLite `executescript` 会改变调用方事务边界；现有目录导入使用 `complete_statement`，已复用库解析能力。
6. nlohmann DOM 全量重序列化会改变声学报告数字格式和字段顺序；本轮只复用字符串编码。

## 验证与剩余边界

最终命令、结果及日志路径见 [verification.md 本轮记录](../verification.md)。
已完成新回归、相关模块消费者、正式程序构建、依赖边界检查及精确格式检查。
未执行部署、发布、ARM 实机、跨机器实网、断电恢复或全量第三方重新构建。
系统测试缺少独立 DCP_TEST_CGROUP_ROOT 时明确跳过；不将跳过或零执行 GTest 记作通过。

本轮没有遗留已确认、已授权且尚未实施的库复用整改项；保留项列出了具体行为或依赖原因。
这份记录证明本轮库复用审查与对应变更，不声称项目所有缺陷已清零。