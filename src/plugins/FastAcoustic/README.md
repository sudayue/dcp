# FastAcoustic算法接入

唯一逻辑操作calculate接收原物理JSON，只输出acoustic_raw_v1紧凑binary。
HTTP使用Accept: application/octet-stream；缺省或单个*/*同样选择binary。
Accept: application/json在执行前返回406。ResultFormat字段拒绝，插件不从正文猜测输出表示。

Plugin负责发布能力、输入快照、一次JSON解析、资源/停止适配和移动交付。
AcousticExecutor复用公共ExecutionCode和ExecutorOutcome，只额外携带求解/编码耗时与实际线程数。
执行器直接独占本代共享ThreadPool，每次调用局部bhc_interface只求解一次；失败、超额或停止不交付部分正文。

ResultParts缺失时返回模式主要结果，显式非空列表完全替换，coordinates只按需。
保留全部11类结果、既有物理公式和唯一TL后处理；NumRays=0继续由原核自动估算。
具体字段、模式和单位见[声学结果协议](../../../docs/prepared-field-protocol.md)。

编码借用成功run的原核快照，复用其数组形状、有效记录范围及TL后处理的有限值保证，不重复扫描校验。
binary计长后一次预留最终字符串，避免大型结果扩容复制，不回解码自产正文。
计长及输出额度统一保证线上数量可表示，写出时不再重复范围或累加溢出检查。
保留原核尚未完整保证的正声源数、有限坐标和发射角约束。请求规则在ReadRequestContext校验一次，
操作与输出编码由框架接纳，插件执行入口不重复核对。
消费者完整校验外部正文，测试将编码结果与原核科学值及独立固定字节夹具对照。

正文无magic、全局头或目录，按固定顺序只写所选结果；3×5 TL恰好15个小端binary64=120字节。
科学记录按Visit字段顺序写出，不复制结构体padding。连续复场每批4096个complex<float>借用写入，
固定记录只建立单条值。正文同时受256MiB及本次额度约束，编码批次和返回前复核停止；额度不是RSS上限。

AcousticResultCodec仅依赖STL和固定科学值。AcousticResultRequest.h解释请求形状，供消费者和执行器复用；
完整物理合法性由原核解析。解码必须保活原始字节，并提供实际发送请求的RequestContext。
AcousticResultSerialization.h是4参内部借用出口，生产Execute和科学测试共同调用，视图不逃逸。

独立二进制夹具位于test/FastAcoustic/reference/compact，.request.json用于关联输入。
旧dar1及JSON输出夹具、性能报告仅作历史证据，不代表当前输出能力。
