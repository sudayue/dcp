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
配置文件保存部署地址、实例选择和必要的诊断选项；业务容量和期限由所属模块维护。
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

任务并发与队列容量由所属运行时维护，基础层不提供内存预算或估算。
独立 POSIX 会话由部署启动器负责，同组派生进程按真实退出清理，RSS 仅作观测。

infra/process 的 `ManagedProcess` 是原生进程有状态监督能力，由三个正式 Main/application 借用装配，
不进入 contracts 或传输值目标。受管环境下在初始化前核验不可变快照、取得实例锁、采集 console、
建立本机控制端口并发布身份，等幂等授权后才进入业务；未受管及 inspection 模式保持原入口行为。
application 发布实际解析描述、业务 UUID 和正常返回码；基础层不解析领域配置、不生成业务 UUID、不替代业务停止。
Describe 仅在调用方提供 declaredName 时核对启动记录名称，不解释描述中的 instance_name 等领域字段。
错误回复本身失败时丢弃该连接；已确认的授权/停止状态继续生效，管理线程按当前生命周期继续或退出。
运行记录及管理请求为版本 1、有界消息，包含 boot/PID namespace/PID tick/程序 inode 和代次，
SO_PEERCRED 只允许运行用户和 root。`ConsoleCapture` 复用 `UniqueFileDescriptor` 独占管道、标准输出备份及日志文件；
构造失败先恢复标准输出，采集线程退出后再自动释放描述符。固定块读取和同步写入轮转，慢磁盘形成背压；
`dcp_process_signal` 通过 pidfd 取得稳定对象、复核 tick 后强杀，旧内核不支持时明确失败，无裸 PID 回退。

`ManagedProcess::Finish` 的退出记录失败诊断可能发生在日志初始化前或 Shutdown 后，
因此保留 stderr；独立 `dcp_process_signal` 的错误也由 stderr 返回给部署脚本。
输出门禁仅允许这两个具体函数的 stderr，不放行同文件其他实现或 stdout。
