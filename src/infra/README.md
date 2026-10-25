# infra — 基础技术工具

维护 config、log、identity、net、file、crypto、memory、storage 等与 DCP 任务规则无关的能力。
infra/json 已删除，JSON 校验由实际业务消费者维护。不包含执行协议或任务通信，不依赖 contracts、Platform、插件框架或领域实现。

identity 的 UUID v4 在进程首次初始化时取得 256 位系统熵，优先读取 getrandom，失败则完整读取 /dev/urandom；
两者均不可用时明确拒绝初始化，不以时钟或固定值伪造根种子。正式 Platform/Plugin 启动先生成进程实例身份。
各线程通过 seed_seq 使用完整根种子、原生 pid、原子线程序号和单调时钟代次派生 mt19937 状态，
初始化后生成不再读取系统熵。支持根种子初始化完成后的普通 fork，子进程重新派生，避免复制父引擎序列；
时钟只作代际域分离。UUID 仅作标识，不作为安全凭证；stduuid 原生随机生成器借用各线程引擎，
负责随机字节、v4 版本、RFC 变体及规范字符串输出；DCP 保留根种子、线程派生和 fork 代次策略。

YamlReader 的 Get/GetOr/Fill 共用类型转换与错误约定；缺失或 null 由可选读取保留调用方默认值，类型不符仍失败。
Contains/Has/Get/GetOr/Fill 查询缺失路径时不插入 YAML 节点；Contains 仍可区分显式 null 与缺失配置。
配置文件保存部署地址、路径、实例 H/M（Model 另有 W）和必要的用户选择；其他业务期限、容量和后台机制使用所属模块的代码默认策略。
资源字段可省略或单独覆盖，默认值由各入口装配：Platform H/M=2048/1024 MiB、声学 H/M=4096/3072 MiB、
Model H/M/W=2048/1024/256 MiB。配置读取边界只负责 MiB/旧字节单位转换和同额度双字段冲突判断，
业务入口在合并默认与覆盖值后校验 0<M<H、Model 的 0<W<M 及容量有效性。
修改静态策略时直接修改所属代码并验证对应行为；升级旧配置模板时删除不再读取的策略项。
YamlReader 只提供路径读取和类型转换，不拥有业务默认值、网络目的地或实例生命周期，也不检查未读取的配置键。

UniqueFileDescriptor 独占 FD，移动转移所有权，Close 撤销所有权并报告关闭结果；排他锁策略归使用者。
crypto::Sha256 是唯一 OpenSSL EVP 适配，流式更新并一次结束，输出固定小写摘要；用于输入快照命名等独立用途；发布身份和任务正文链不依赖摘要。
storage::FileStore 只管理临时载荷的文件预留、写入事务、校验提交、读取权和物理释放，不提供 SQLite 索引、TTL 或持久恢复模式。
FileLease 保持文件及目录锁到真实读取结束；activeReaders 统计成功转交且尚未释放的实际租约，没有 maxReaders 下载准入额度。
日志宏只在当前等级或 backtrace 启用时求值，Release 的 DBGLOG 编译期消除；spdlog 维护来源文件名与日志父目录创建。
logging 仅读取 level（DEBUG/INFO/WARN/WARNING/ERROR，大小写不敏感）和 console；无效等级在加载时失败。
日志路径由具体进程按固定布局装配，不从 YAML 读取；滚动策略固定为每文件 50 MiB、保留 5 份归档，LogConfig 保留代码装配和测试注入能力。

infra/payload 的 Payload 仅持有字节或文件读取权，不携带业务格式，复用 storage/crypto/identity。
公共业务值与线上合同归 contracts，格式元数据由任务和交付接口维护，共同执行通信归 transport。

memory::MemoryBudget 是单进程共享的准入账，MemoryLease 随实际正文所有权移动、拆分或合并。
普通用途不能使用保护区；运行、恢复与必要传输可以使用关键额度。释放、缩减租约前必须销毁对应缓冲，
容量统计与 cgroup 的 RSS、页缓存等指标分别展示。VerifyProcessMemoryBoundary 在正式运行及校验阶段
加载算法或启动线程前，根据进程成员与实际挂载点自动识别 memory controller，读取 cgroup v1/v2 的实际硬边界。
v2 保持 memory.max=H、memory.swap.max=0 和 memory.oom.group=1；v1 要求 memory.limit_in_bytes=H、
memory.swappiness=0、层级计费及内核 OOM 处理启用，memsw 控制文件存在时也要求其上限为 H。
v1 允许系统 swap 启用，使用 memsw=H 将内存与 swap 合计限制在 H；swappiness=0 仅作为回收偏好，
不宣称单组绝对禁止换出。内核没有 memsw 控制能力时，只有确认系统未启用 swap 才接纳，不修改系统 swap。
混合环境优先识别实际绑定 memory 的 v1 层级，匹配 mount root 和可见挂载范围，检查祖先及层级有效上限。
v2 的祖先被局部挂载遮蔽时拒绝运行；v1 只有在层级统计能够覆盖不可见祖先时才接纳局部挂载。
没有兑现实际生效的 H 或必要资源能力就拒绝继续，不通过环境变量跳过原生校验。
该模块不决定任务调度、热度或磁盘策略，部署侧复用内核及 systemd 委派维护受限叶。

process/ProcessIdentity 是独立窄目标，从操作系统采集本进程 PID 和 /proc/self/stat 的启动 tick；
解析保留原始单位并处理 comm 内的空格、换行和括号。读取或解析失败抛异常，不生成替代身份。
无管道时不改变运行行为；管道类型、写端权限、非阻塞写入及 SIGPIPE 保护在边界处理。
何时达到正式启动与登记完成由 Platform 和插件装配决定，infra 不监督进程或管理角色。
YamlReader::FromNode 让原生候选 YAML 复用既有配置校验，不引入 Python YAML 运行依赖。
