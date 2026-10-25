# 已准备 Bellhop 断面协议 v1

注册操作为 `dcp.acoustic/calculate`，JSON → Binary；HTTP 入口为
`POST /api/dcp/v4/plugins/dcp.acoustic/calculate`。一次同步 POST 等待完整结果，成功返回 200、
`application/octet-stream` 和精确 `Content-Length`。不包装 JSON，不添加专用结果响应头。
输入沿用原 fastAfModel 物理 JSON、字段大小写、单位和 `Boudnary` 拼写。
一次请求对应一个水平方位断面；CalTL/Scjs 继续负责环境准备、工况、方位、统计和最终业务文件。

## 输入、模式与结果选择

`Content-Type: application/json`。调用者保证物理参数合法，原核不增加物理参数预校验或数值分配规模限制；
不能计算时按原解析器/算法错误路径失败。`RunType` 缺省为 `Coherent`，`NumRays=0` 保留自动估算。
业务请求不选择线程数；旧 `NumThreads` 忽略，由实例 `max_running` 决定共享池大小和本次有效线程配额。
原 threadId 跨步分配声线，各请求只等待自己的任务组，执行中不轮询取消或期限。

| ResultFormat | 行为 |
| --- | --- |
| 不提供 | 单频、矩形 Coherent/Incoherent/SemiCoherent 维持 BTL1；其他已接入模式返回 BAC1 |
| `btl1` | 仅上述单频矩形 TL；不符合时 400，不丢弃其他结果后伪装为 TL |
| `full` | BAC1，返回该次求解已实际生成且仍有效的数据 |

未知 ResultFormat 明确失败。RAM/KRAKENC 后端不在接入范围内。
场、Arrivals、EigenRay 仍只接入原核安全的矩形网格；Ray 路径沿用原核网格要求。
宽带仅接入原核实际支持的 C/I/S 场，不增加宽带事件、宽带到达或宽带声线计算。

| RunType | BAC1 主要结果 |
| --- | --- |
| Coherent / Incoherent / SemiCoherent | 单频 TL、各声源场；开启垂直阵时另有阵场和阵元权重 |
| CoherentReverb / IncoherentReverb / SemiCoherentReverb | 上述单频场及 TL 追迹事件 |
| Ray / LightRay / ReverbRay | 有效轨迹；按原模式生成 Ray 事件 |
| HfmReverb | 轨迹及 HFM 边界/体积事件，保留原记录顺序，不计算最终 RL |
| Arrivals | 按声源、接收深度、接收距离分组的到达记录 |
| EigenRay | 原核保留的有效本征轨迹 |
| EigenArrivals | 到达记录及本征轨迹；二者不承诺逐条对应 |
| C/I/S 的多频输入 | 加权平均强度、频率及权重；开启垂直阵时另有等效阵场、留存的逐频声源场与逐频阵元权重 |

原解析器接受的别名包括 LightweightRay、HFMReverb、EigenRayArrivals、ArrivalsEigenRay。
原核启用碰撞附带输出时，BAC1 交付有效碰撞记录，不额外调用 CSV/JSON 文件导出器。

结果上限沿用原插件代码中的固定发布策略，设为 256 MiB，不新增 YAML 配置项；
同一值用于发布、verify、describe_config、运行时接纳和编码，运行时更小的结果额度仍生效。
完整结果超限返回资源不足，不截断轨迹、事件或到达记录。BTL1 仍保留 4,000,000 个 TL 值的兼容网格边界。
输入发布上限为 60 MiB；实际 HTTP 接收上限独立由平台合同决定，不能由发布上限推断入口接纳能力。

## BTL1：兼容二维 TL

12 字节头后连续存放深度主序 IEEE754 binary64，全部小端，单位 dB。

| 偏移 | 字段 | 类型 |
| ---: | --- | --- |
| 0 | Magic | ASCII `BTL1`，4 字节 |
| 4 | NRz | uint32 |
| 8 | NRr | uint32 |
| 12 | TLout | binary64[NRz × NRr] |

索引为 `depthIndex × NRr + rangeIndex`。完整长度必须等于 `12 + NRz × NRr × 8`，
默认 3 × 5 网格为 132 字节。深度和距离轴来自请求；维度为正、乘积至多 400 万。
已有请求上下文时逐维核对，不能只比较乘积。编码前保证 TL 有限；未知标识、截断、尾随字节拒绝。
不包含实际线程数、任务身份、独立版本、flags 或 C++ 对象布局。

## BAC1：完整有效结果

所有整数、浮点标量采用小端；float/double 分别为 IEEE754 binary32/binary64。
不传输原核指针、结构体填充、无效预分配尾部或本机 `std::complex` 布局。

| 位置 | 字段 | 类型 |
| --- | --- | --- |
| 固定头 0 | Magic | ASCII `BAC1`，4 字节 |
| 固定头 4 | blockCount | uint32，至少 1 |
| 随后目录，每项 16 字节 | type / schemaVersion / payloadBytes | uint32 / uint32 / uint64 |
| 目录之后 | 块正文 | 按目录顺序连续排列，无间隙 |

每块 schemaVersion 为 1。首块必须为 type=1，后续不能再出现 type=1；允许同一数据块类型重复，
通过 metadata.role/frequency_index 区分。整包长度精确等于 `8 + 16 × blockCount + sum(payloadBytes)`。
未知块、版本、标量编码、维度乘积溢出、截断或尾随字节拒绝。

每个块正文依次为：

1. uint64 `metadataBytes`，随后是该长度的 UTF-8 JSON 对象（描述角色、单位和可用性）。
2. uint32 `columnCount`。
3. 每列：uint32 `nameBytes`、UTF-8 列名；uint32 `scalarType`；uint32 `rank`；
   uint64 `dimensions[rank]`；uint64 `elementCount`；连续标量正文。

列名非空且块内唯一；维度乘积必须等于 elementCount。rank=0 的乘积为 1；零长度维度表示合法空列。
标量编码：1=int32、2=uint64、3=float32、4=float64、5=uint8。列的单位记录在 metadata.units。
复数使用最后一维 2，依次 real、imag，保持原数值精度和 NaN 位模式。

| type | 内容与关键列 |
| ---: | --- |
| 1 | 元数据及坐标：sourceDepths、receiverDepths、receiverRanges（m），launchAngles（rad）；线程数、各轴数量、运行模式、单频频率及可用性 |
| 2 | TL float64[depth,range]，dB；selection 标记首声源或垂直阵 |
| 3 | 场 values float32[source,depth,range,2] 或阵场 float32[depth,range,2]；role、quantity 描述物理含义 |
| 4 | 声线 offsets uint64[rayCount+1]、SrcDeclAngle（deg）；有效点 x、t、p、q、c、Amp、Phase、tau、上下反射次数；普通声线另有 sourceIndex/angleIndex |
| 5 | 到达 offsets uint64[cellCount+1]、MaxNPerSource；A、Phase、四个发射/接收角、delay[record,2]、上下反射次数 |
| 6 | 事件 offsets、声源/声线/事件身份、时间/距离/深度/路径长度、边界类型/来源、掠射角/损失/振幅、局部声速、介质、方向/法线/切线及有符号动态声线 p/q；HFM 另有有效 frequencyIndex |
| 7 | intensity float32[depth,range]，frequencies（Hz）、weights；quantity=weighted_mean_intensity |
| 8 | 阵元 depth、amplitude、phaseRad、soundSpeed、weight[record,2]；逐频时带 frequency_index |
| 9 | 碰撞 offsets、NumBotBnc、x1/z1/x2/z2（m） |

offsets 起始为 0，区间 `[offsets[i],offsets[i+1])` 为第 i 组有效记录。
普通声线按声源再发射角排列，仅复制各 rayResult 的 Nsteps 个有效点，不按 RayMem 完成顺序序列化。
Arrivals 分组索引为 `((sourceIndex × depthCount) + depthIndex) × rangeCount + rangeIndex`。
事件按原任务组及原追加顺序排列，边界事件和体积事件不保证整体按时间排序；boundaryType 为 uint8 ASCII。
列名和逐列单位可由独立解码器完整列出，不能通过猜测字段次序读取。

### 原核可用性与科学含义

- C 模式源场是归一化复声压；I/S 是等效振幅，不能解释为相干相位。
- 宽带阵场是 `sqrt(meanIntensity)+0i`，quantity 标记 no_phase；未开阵列时逐频声源场没有留存，不把最后一频残留缓冲冒充全频数据。
- 速度贡献的原核代码未计算，metadata.velocity=`not_computed`，不把零缓冲输出为有效速度。
- Eigen 源/接收器对应关系未留存，association=`not_retained`；不读取未填充 hits，也不重建虚构关联。
- 二维 Arrivals 的方位角为合法 NaN；保留原后处理顺序。原核每格 MaxNArr 容量可能舍弃较弱记录，truncation_status=`unknown`，不承诺全到达无丢弃。
- HFM pathLengthM 沿用原 time×localSpeed 估计；反射损失符号沿用 `20log10(after/before)`；体积损失字段的默认值标记未计算。返回事件不是最终混响 RL。
- 事件 boundaryMediumValid=0 时介质三列为 NaN；普通短格式边界未初始化介质，非介质边界和体积点也不提供虚构介质值。有效半空间/颗粒介质且原核已初始化时为 1。
- 普通 TL/Ray 事件 frequencyIndex 原核未初始化，因此不交付该列，显式标记 `not_initialized_in_original`；HFM 已初始化时才交付。

## 失败、取消与消费者

语法或明确参数错误返回 400，资源不足 503，业务期限 504，算法/传输失败 502，存储或内部错误 500；
编码不匹配 415。失败沿用有限 JSON code/message 与已接纳调用的关联信息。
取消/期限只在求解外围检查；已开始的声学单任务自然执行到返回，资源保留至真实退出。
响应丢失或截断不得盲目重提；先校验 Content-Length、目录、列形状及完整长度，再交付数据或替换文件。

`examples/FastAcoustic/FullResultClient.py` 使用标准库调用和独立 BAC1 解码器；
`FullResultMain.cpp` 为 C++ 离线解码示例，只依赖 codec 和 JSON，不链接执行宿主或求解器。
旧 HttpClientMain.py / DcpFastAcoustic.cpp 继续消费 BTL1；正式 Global/Scjs 调用点未切换。
原 Bellhop 七参数文件 TL 入口与新增内存完整结果入口并存；HFM 文件入口恢复事件返回。
插件日志的 parse/solve/encode/total 为各自单调时钟区间，HTTP 总耗时包含等待与完整接收，不能称为纯网络耗时。
