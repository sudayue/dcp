# infra — 基础技术工具

维护 config、log、identity、net、file、crypto、storage 等与 DCP 任务规则无关的能力。
infra/json 已删除，JSON 校验由实际业务消费者维护。不包含执行协议或任务通信，不依赖 contracts、Platform、插件框架或领域实现。

YamlReader 的 Get/GetOr/Fill 共用类型转换与错误约定；缺失或 null 由可选读取保留调用方默认值，类型不符仍失败。
配置文件只保存部署地址、路径和必要的用户选择；业务期限、容量和后台机制使用所属模块的代码默认策略。
修改静态策略时直接修改所属代码并验证对应行为；升级旧配置模板时删除不再读取的策略项。
YamlReader 只提供路径读取和类型转换，不拥有业务默认值、网络目的地或实例生命周期，也不检查未读取的配置键。

UniqueFileDescriptor 独占 FD，移动转移所有权，Close 撤销所有权并报告关闭结果；排他锁策略归使用者。
crypto::Sha256 是唯一 OpenSSL EVP 适配，流式更新并一次结束，输出固定小写摘要；用于输入快照命名等独立用途；发布身份和任务正文链不依赖摘要。
storage::FileStore 管理文件预留、写入事务、校验提交、读取权和物理释放。读取名额使用 maxReaders，内部缓存移交不占读取名额；FileLease 保持文件及目录锁到真实读取结束。
日志宏只在当前等级或 backtrace 启用时求值，Release 的 DBGLOG 编译期消除；spdlog 维护来源文件名与日志父目录创建。
logging 仅读取 level（DEBUG/INFO/WARN/WARNING/ERROR，大小写不敏感）和 console；无效等级在加载时失败。
日志路径由进程的 log_file 部署项提供；滚动策略固定为每文件 50 MiB、保留 5 份归档，LogConfig 保留代码装配和测试注入能力。

infra/payload 的 Payload 仅持有字节或文件读取权，不携带业务格式，复用 storage/crypto/identity。
公共业务值与线上合同归 contracts，格式元数据由任务和交付接口维护，共同执行通信归 transport。

process/StartupReadiness 是独立窄目标，只拥有继承的 DCP_READY_FD 管道并发送一次 READY。
无管道时不改变运行行为；管道类型、写端权限、非阻塞写入及 SIGPIPE 保护在边界处理。
何时达到正式启动与登记完成由 Platform 和插件装配决定，infra 不监督进程或管理角色。
YamlReader::FromNode 让原生候选 YAML 复用既有配置校验，不引入 Python YAML 运行依赖。
