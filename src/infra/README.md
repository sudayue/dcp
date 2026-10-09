# infra — 技术基础设施

公共业务值合同位于 contracts。infra 通过窄目标实现协议通信、数据存储与传输、配置、日志、身份、网络和 JSON 工具，
不承担任务调度、执行授权、登记恢复或业务终态决定，不链接 Platform、插件宿主或声学实现。

protocol 保存通用 v4 Proto、codec 与通信客户端。声学 Proto 属于 modules/acoustic/protocol；两处共用生成规则，
每个文件只生成一次。发送端只编码已确认结果，无法编码通过传输错误报告；接收端保留独立信任边界复核。
TaskInvocationClient 维护子调用、执行确认、报告和子取消；ExecutionControlClient 只查询/取消实际执行。
关闭业务准入时保留退出控制，最终报告后关闭并排空全部通信尾部。

data 维护 BlobStore、ProducerDataStore、摘要、DataReadLease 和数据通信。来源发布权与读取借用分别管理；
业务服务决定经授权的 scope/根撤销，存储只撤销关联来源并保证在途读取不被截断，实际容量覆盖最后使用者退出。
读取租约统一校验完整长度与 SHA-256；执行合同不反向依赖存储或传输。统计和运行参数归 data。

config/log/identity/net/json 各自提供必要窄目标；配置文件路径及业务默认值由各进程入口明确提供。
YamlReader 的 Get/GetOr/Fill 共用类型转换与错误约定，每次读取只查找一次路径；缺失或 null 仍由可选读取
保留调用方默认值，存在但类型不符仍失败。数据引用与退出 scope 的完整比较复用 contracts 的值运算符，
协议解码、实例/期限复核和资源排空继续由各自边界执行。
