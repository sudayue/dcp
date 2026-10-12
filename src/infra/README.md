# infra — 基础技术工具

维护 config、log、identity、net、file、crypto、storage 等与 DCP 任务规则无关的能力。
infra/json 已删除，JSON 校验由实际业务消费者维护。不包含执行协议或任务通信，不依赖 contracts、Platform、插件框架或领域实现。

YamlReader 的 Get/GetOr/Fill 共用类型转换与错误约定；缺失或 null 由可选读取保留调用方默认值，类型不符仍失败。
配置文件路径、业务默认值、网络目的地和实例生命周期由所属进程装配提供。

UniqueFileDescriptor 独占 FD，移动转移所有权，Close 撤销所有权并报告关闭结果；排他锁策略归使用者。
crypto::Sha256 是唯一 OpenSSL EVP 适配，流式更新并一次结束，输出固定小写摘要；Model 的包规则和声学映像选择归各自消费者。
storage::FileStore 管理文件预留、写入事务、校验提交、读取权和物理释放。读取名额使用 maxReaders，内部缓存移交不占读取名额；FileLease 保持文件及目录锁到真实读取结束。
日志宏只在当前等级或 backtrace 启用时求值，Release 的 DBGLOG 编译期消除；spdlog 维护来源文件名与日志父目录创建。

infra/payload 的 Payload 仅持有字节或文件读取权，不携带业务格式，复用 storage/crypto/identity。
公共业务值与线上合同归 contracts，格式元数据由任务和交付接口维护，共同执行通信归 transport。
