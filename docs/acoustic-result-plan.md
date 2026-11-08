# 声学双格式输出实施计划（历史方案）

> 本文保留历史讨论，已由[当前CBOR协议](prepared-field-protocol.md)和[插件设计](../src/plugins/FastAcoustic/README.md)替代；不作为现行实现或验收依据。

日期：2026-11-02。状态：**已核对源码，待实施；本轮仅维护计划文档，不修改实现、不构建、不运行服务。**

最终讨论方向：同一声学计算支持两种输出表示——`binary` 使用“实际请求＋固定布局合同”，`json` 使用可独立结构化解析的 JSON。
外部统一使用同一个 `/calculate` 接口，通过 HTTP `Accept` 选择 `application/octet-stream` 或 `application/json`。
**不采用 `/calculate_json` 或第二个公开业务操作。** 当前内部“一个operation固定一种输出”的限制，需要在合同/执行选择层正式调整，
在接纳前确定并冻结本次输出编码；不通过改变请求Content-Type、解析物理正文或猜响应内容实现协商。
这扩大了原“不改公共框架/HTTP/RPC”的边界，必须在P0核对完整影响；Model ABI、数值算法与线程池机制保持原约束。

## 1. 目标、非目标与完成定义

目标：

- 删除当前 DAR1 正文中的48字节包头、每项32字节目录、运行统计和可推导的重复长度。
- binary 无 magic、类型标签、通用目录或 JSON 元数据；纯3×5 TL为15个小端 binary64，共120字节。
- JSON 保留必要业务自描述，直接从同一次求解的有效数据序列化；不经二进制解码、CSV/TXT文件或全量通用列中转。
- 请求选择结果内容与返回表示，客户端按真实响应 MIME 处理，不静默切换格式或重新提交计算。
- 保留11类结果、13种规范模式及已有别名、单/多频、阵列、合法空结果、不可用事实与现有科学后处理。
- DCP、Python/C++示例、Postman四脚本、打包验收及 dcp-client 同步迁移。

非目标：

- 不修改数值公式、浮点运算顺序、Gaussian/dB换算、ThreadPool、bhc_interface 或原核输入解析。
- 不新增求解模式、宽带TL/事件/到达或未实现的速度计算，不切换 Global 正式调用点。
- 保持候选结果只交付字节、TaskStream按本次冻结编码核对、Model ABI和存储生命周期；按单接口选择需要调整操作能力与调用选择合同及必要RPC表达。
- 不兼容旧BTL1/BAC1及当前未发布的DAR1描述层；历史源码、字节夹具与验证产物保留，不覆盖。
- 不新增第三种自描述二进制，也不引入Protobuf/FlatBuffers、二进制base64或通用序列化框架。
- 不提交、部署或发布；不回退现有累积改动，不处理无关.tmp目录。

完成定义：接口选择→精确操作冻结→一次求解→对应编码→正确MIME及正文→消费者解码/保存形成完整闭环，
并由科学对照、失败/停止、真实拓扑及同数据性能证据支持；此前旧格式的通过记录不作为新格式通过证据。

## 2. 源码核对结论与必须修正的假设

| 核对事实 | 代码证据 | 对实施的约束 |
|---|---|---|
| 一个 operation 只有一种输出编码，操作名必须唯一 | src/contracts/PluginContract.h:43；PluginContract.cpp:94 | 不能同名注册JSON/Binary两个签名 |
| 作者候选结果只有字节，Runtime按选中操作标记编码 | src/plugins/framework/api/ExecutorOutcome.h；execution/PluginRuntime.cpp:108 | 不能仅修改声学ResultFormat字段后动态返回另一种编码 |
| HTTP MIME来自Job接纳时冻结的输出编码 | src/platform/api/HttpGateway.cpp:295 | 不按正文内容猜MIME，不将JSON字节标成octet-stream |
| HTTP目前只开放/calculate，根请求不携带指定操作 | src/platform/api/HttpRoute.cpp:54；job/JobService.h:34 | 只在插件增加calculate_json仍不能被HTTP调用 |
| 默认根选择优先calculate，否则仅允许唯一操作 | src/platform/node/NodeDirectory.cpp:443 | 增加输出选择时保留原默认操作选择行为，避免破坏Model等消费者 |
| 原核完整结果主要是数组与C++记录 | resources/fastaf/include/bhc_params.h:950 | JSON仍需一个薄的算法结果序列化出口 |
| to_json导出配置；现有结果出口多为TXT/CSV/SHD | resources/fastaf/src/module/bhc_interface.cpp:1598、3483 | 不把配置JSON当结果，不走文件落盘再读回 |
| 只有部分特征报告已有JSON出口 | resources/fastaf/src/module/bhc_interface.cpp:1535 | 仅在数据范围、精度、有效性相同时复用；不额外计算报告代替所选原始结果 |
| 原核支持自动数量及默认输入 | input_Angles.hpp；input_Sz_Rz_RR.hpp；input_Freq.hpp | binary并非仅按请求字面数值猜形状；保留无法可靠推导的实际局部数量 |
| Global旧JSON解析器含null→160及TL上限160的业务处理 | Global/models/fastAfModel/AcousticHttpBridge.cpp:parse_service_output | 新JSON消费者不能直接复用该有损解释；只复用HTTP字节传输能力，不改Global |

当前实现仍是48字节头＋32字节目录。此前 docs/dar1-layout.json 已被更新为精简草案，**不是现行生产字节的完成证据**；
阶段P0需要核对和冻结本计划对应的新profile，再同步现行协议文档。下方保留的历史方案均不再作为本轮实施约束。

## 3. 接入合同：单一接口，通过Accept选择返回格式

统一入口：`POST /api/dcp/v4/plugins/dcp.acoustic/calculate`，唯一逻辑操作仍为`calculate`。
请求正文均为原物理JSON，`Content-Type: application/json`；格式选择使用请求头`Accept`。

| Accept | 成功响应Content-Type | 正文 |
|---|---|---|
| application/octet-stream | application/octet-stream | 请求关联的紧凑binary |
| application/json | application/json | JSON结果 |
| 缺失或*/* | application/octet-stream | 声学操作默认binary |

- Accept只允许单一明确媒体类型，允许首尾空白和大小写差异；缺省或单个*/*使用操作默认值。空值、多值、q或其他参数、其他通配、未知或操作不支持的类型均返回406。
- HttpServer复用现有媒体类型映射，内部只传一个requestedOutputEncoding；Node复用ResolveOutputEncoding校验已冻结发布的支持集合。删除HttpAccept模块、OutputEncodingPreference及quality，不维护通用Accept选择解析器。
- 请求Content-Type只描述输入，不决定输出；不能为了拿binary把JSON正文标记成octet-stream。
- `RunType`决定计算模式，`ResultParts`决定结果集合，Accept决定输出表示；不在物理正文中再放第二套ResultFormat选择事实。
- 输入正文保持原字节；平台处理HTTP输出选择及已发布能力，不读取物理JSON。选择结果必须在Job接纳、结果预算和执行绑定前冻结。
- 成功响应Content-Type必须与冻结编码和实际正文一致，并设置Vary: Accept。错误保持原JSON错误合同；406不伪装成计算成功或改格式求解。
- 不支持的表示不得静默切换；一次调用只求解一次，只生成本次选中的表示。两次独立请求分别执行。

### 需要调整的内部合同

改造前PluginOperation仅有一个outputEncoding，Validate按操作名唯一，Runtime与HTTP按该固定值建立结果编码。
这个限制不能暴露成两个业务接口，也不能仅靠插件内ResultFormat分支绕过。

推荐内部方向：一个逻辑operation声明支持的输出编码集合及明确默认值；调用选择携带本次选定输出编码。
能力集合与本次选择分别表达，禁止用重复operation名伪装不同签名。已有单输出operation自然表示为单元素集合。
缺省Accept使用各操作的默认表示；声学为binary，Model等单输出操作保持自身默认值，不能全局强制binary。

P0必须完整核对并冻结以下链路：

1. PluginContract的能力声明、校验、集合顺序/去重、等价比较及发布/发现描述。内部RPC以固定uint32能力掩码表示三种编码，0/未知位拒绝；公共值与HTTP仍为支持集合。
2. HTTP映射单一Accept→根调用输入传递requestedOutputEncoding→Node按冻结发布的操作能力校验，接纳前确定唯一编码；不能跨版本兜底。
3. 执行绑定、候选结果、Runtime与Stream使用本次冻结编码；候选仍只交付字节，不做“执行结束后才决定MIME”的动态猜测。
4. 登记/发现、PublishTask/ExecuteTask、任务合同等涉及声明或选择的RPC字段与codec。逐项确认已有字段是否足够，只有缺少表达时才修改schema。
5. RPC无HTTP头的调用端显式提供输出期望或使用操作默认值；Model仍为单输出JSON，不修改Model ABI。
6. 输入编码与输出选择独立；未知编码、空能力集合、默认值不属于能力、错误回执编码均拒绝。

PrepareRoot已有5个参数，新增选择事实应汇入有真实含义的根选择输入值，不能直接扩成6个参数；Node不得依赖Job实现类型。
保留既有/calculate默认操作选择、版本冻结、租约、容量、取消和真实退出规则，不借格式选择扩大其他生命周期整改。

**范围说明：本计划不再承诺公共框架和RPC绝对不改。** 只修改单operation多输出能力及调用前冻结编码所必需的部分，
不把JSON/Binary生成逻辑放进平台或框架。取消上一版两个公开操作与calculate_json路由的建议。

## 4. 结果选择与请求关联合同

沿用默认矩阵与已有别名：

| 模式 | 默认所选结果 |
|---|---|
| 单频Coherent/Incoherent/SemiCoherent | tl |
| 多频Coherent/Incoherent/SemiCoherent | broadband_intensity |
| CoherentReverb/IncoherentReverb/SemiCoherentReverb | tl、events |
| Ray/LightRay | rays |
| ReverbRay/HfmReverb | events |
| Arrivals | arrivals |
| EigenRay | eigen_rays |
| EigenArrivals | arrivals、eigen_rays |

- 显式非空ResultParts完全替换默认集合，拒绝空、重复、未知、错误类型及模式不支持的项；两种格式规则相同。
- 不因选择某个结果改变RunType、开启阵列或增加求解。碰撞仅在单频C/I/S及其混响模式显式选择时启用既有采集器。
- 统一结果顺序：tl、source_fields、array_field、rays、eigen_rays、arrivals、events、broadband_intensity、array_weights、collisions、coordinates。
  binary依此读取，不按ResultParts数组本身的排列解释。
- decoder关联的是**实际发送的JSON**。FullResultClient注入ResultParts、界面规范化或默认选项后，必须冻结最终请求，不能关联修改前的输入文件。
- 接收轴数量的固定解释：数组取长度，对象取NRz/NRr；缺省轴沿原核当前默认NRz=11、NRr=10；缺省RunType=Coherent、freq=100Hz。
  单元素频率数组仍是单频，多频列表长度决定默认主要结果；这些可见形状规则列入固定profile并与原核对照测试。
- 不在各语言重写NumRays=0的估算、束控或科学算法；自动声线数、阵列实际源数、实际发射角等通过对应结果的必要局部数量/记录或coordinates表达。
- 显式ElementDepths优先于ElementCount、阵列覆盖SrcDepth、频率权重归一化等，序列化使用实际原核数据，不能简单回显请求。
- 默认仍不额外返回完整坐标；coordinates显式选择。JSON“独立解析”指结构与已返回量的语义，不承诺还原未返回的坐标或复现整个计算环境。

binary无法仅从正文发现“错误请求恰好同形状/同长度”的关联错误。禁止声称所有错配都可检测；关联责任由调用与保存工具承担。

## 5. binary固定布局：保留数据边界，不保留通用描述层

约定小端；浮点IEEE754；计数/分组索引用u32，当前256MiB正文上限足以覆盖其表示范围。按字段写出，不复制C++结构体padding。
以下为P0需要用实际原核形状核对并冻结的profile字段表，**不含1字节类型标签**；类型来自请求所选集合。

设N=请求规范化后的depthCount×rangeCount；G为结果实际分组数；`ends[G]`为各组累计记录终点，起点0隐含，末项就是总记录数，G=0时总数为0。
不再另外传总记录数、最大预分配容量、正文长度或固定为零的保留字段。

| 所选结果 | 正文字段及顺序 | 解释 |
|---|---|---|
| tl | f64[N] | 首源或阵列合成按请求物理配置确定；3×5恰好120B |
| broadband_intensity | f32[N] | 原有加权聚合平均声强，不新增宽带TL |
| source_fields | status:u8；可用时actualSourceCount:u32、actualFrequencyCount:u32，随后f32[freq][source][depth][range][real,imag] | 合并全部源/频，不为每组合附目录；未留存返回NotRetained |
| array_field | status:u8；可用时f32[N][real,imag] | 单频合成或宽带等效场；阵列关闭为NotComputed；无相位事实由请求模式/频率及固定规则解释 |
| rays | actualSourceCount:u32、rayCount:u32，RayDescriptor[rayCount]，ends:u32[rayCount]，RayPoint[末项] | 保留实际来源和发射角；局部源数用于来源校验，自动数量不从请求NumRays猜 |
| eigen_rays | rayCount:u32，launchAngleDeg:f64[rayCount]，ends:u32[rayCount]，RayPoint[末项] | 源/角关联未留存是固定事实，不反复写-1占位 |
| arrivals | actualSourceCount:u32，ends:u32[actualSourceCount×N]，Arrival[末项] | 源→深度→距离顺序，空接收单元通过重复终点表达；截断情况仍未知 |
| events | groupCount:u32，ends:u32[G]，Event[末项] | 原核组序及组内追加序，不改为全局时间排序 |
| array_weights | status:u8；可用时frequencyCount:u32；每频率elementCount:u32、ArrayWeight[elementCount] | 使用实际阵元，不假定各频率缓冲长度或重算权重 |
| collisions | groupCount:u32，ends:u32[G]，Collision[末项] | 默认不采集；仅显式合法模式启用 |
| coordinates | source/depth/range/angle/frequency五个u32数量；六组f64数组 | 顺序sourceDepths、receiverDepths、receiverRanges、launchAngles、frequencies、weights；权重长度等于频率数 |

- status仅出现在source_fields、array_field、array_weights：0 Available、1 NotComputed、2 NotRetained；未知值拒绝，不可用之后没有数据正文。
- “没有该段”表示未选择；可用且记录数为0表示合法空结果；不可用不得用零数组伪装。
- 原有固定科学记录字段及单位保留：RayDescriptor16B、RayPoint112B、Arrival48B、Event270B、ArrayWeight48B、Collision36B。
  eigen_rays仅复用实际角度/点记录，不携带不存在的关联。
- 同一字节包中不存模式、执行线程、耗时、反弹统计、全局源/频/网格计数或通用flags。计数只在无法从请求/既有字段可靠推导的对应结果内部出现。
- kNoPhase等科学事实由binary profile与请求解释；普通事件frequencyIndex=-1、HFM实际索引、无效介质NaN等实际记录值保留。
- 解码检查乘加溢出、数量与可读字节、单调终点、记录边界、TL有限值、实际源索引及最终恰好消费全部正文；先校验再分配。
- 接收网格缺省或别名等形状规则必须与直接原核解析对照；规范化不足时修合同/局部计数，不能新增物理求解来猜输出。

## 6. JSON输出合同：薄序列化，保留独立结构解析能力

原核目前没有覆盖11类基本结果的完整JSON字符串可直接透传。需要在声学算法接入边界补对应序列化，
沿用现有字段含义和有效记录范围；不包装成columns/rank/scalar_type，不先生成binary再解码成JSON。

建议顶层为对象，含一次规范化RunType及按ResultParts选择的具名结果；未选择结果不出现。示例数值仅用于说明形状：

```json
{
  "RunType": "Coherent",
  "tl": {
    "selection": "first_source",
    "NRz": 3,
    "NRr": 5,
    "TLout": [10,11,12,13,14,15,16,17,18,19,20,21,22,23,24]
  }
}
```

| 结果 | JSON组织要求 |
|---|---|
| tl | NRz、NRr、深度主序TLout；selection明确first_source或array_sum |
| source_fields | status；可用时实际网格，values按[频率][源][格点][实,虚]组织；科学相位有效性明确 |
| array_field | status；可用时实际网格、values[格点][实,虚]、has_phase；不能把宽带0虚部当物理相位 |
| rays | 每条声线含实际sourceIndex、angleIndex、launchAngleDeg、points；数组长度给出数量 |
| eigen_rays | association=not_retained；每条实际角度与points，不伪造来源关联 |
| arrivals | truncation=unknown；按[源][深度][距离][到达记录]组织，保留空接收单元与原核后处理顺序 |
| events | groups数组与具名事件记录；原核未计算的体积损失事实单独说明；不输出未初始化介质值 |
| broadband_intensity | 实际网格与平均声强values，源/频率聚合规则固定，不命名为TL |
| array_weights | status；可用时按实际频率分组的具名阵元记录 |
| collisions | 原核分组的具名碰撞记录 |
| coordinates | 六组实际数组，JSON数组长度表达计数，不再重复发送六个长度 |

P0逐一冻结具名记录的字段对应、层级、单位和独立JSON夹具；优先沿用已有有效提取规则，确有现成合用的JSON序列化才复用。
JSON结构本身负责自描述，不再加DAR1通用包头、通用目录、外层result字符串或嵌套转义JSON。

数值约定：

- 有限值用JSON number，double使用可往返精度；float32不得因格式化再次量化。TL仍只允许有限值。
- 科学非有限值明确编码为字符串`"NaN"`、`"Infinity"`、`"-Infinity"`；消费者只接受这些约定token。
  不输出裸nan/inf，不依赖nlohmann默认将三者都变为null；null不混用为数值非有限或正常空数组。
- 复数固定[real,imag]；分量各自按上述数值规则处理。
- 无效介质仍明确标记有效性，数值为NaN token；正常2D方位角NaN、普通事件未初始化频率索引等保持既有事实。
- binary保留浮点位模式；JSON承诺数值与特殊值语义，不承诺NaN payload或跨语言再次序列化的signed-zero位级往返。
- 当前ID/计数使用i32/u32，实际正文额度内的数组计数可被JS精确表示；不向新JSON重新加入无用途的64位执行统计。
- 两种格式同一逻辑数据对照；新消费者不调用Global旧JSON解析器的null替代及TL裁剪逻辑。

## 7. 执行与所有权：一次求解，两个直接编码出口

```text
HTTP Accept选择并冻结输出编码
  → Plugin快照＋一次JSON解析，释放原文
  → Executor接管DOM，校验模式/ResultParts
  → 本次局部bhc_interface，用实例常驻池求解一次
  → 复用唯一TL后处理与有效记录提取规则
  → 仅生成所选binary或JSON正文
  → 移动交付Runtime，Platform/BFF原样发送
```

- 一个AcousticExecutor实例私有拥有一个常驻池；两种格式共享实例max_running、队列和真实退出边界，不各建一套池或翻倍活动额度。
- 格式是插件私有执行选项，不能让Executor借用整个框架上下文；Plugin根据本次已冻结的输出编码设置格式，未知编码不默认当binary。
- 两种writer复用模式接纳、结果选择、坐标/权重、TL数学及科学有效性规则；不各复制一次完整求解入口。
- 原核活到编码全部结束；连续数组短期借用，私有记录逐条转成小型自有值，结果视图不逃逸；不构建全量通用结果DOM/列容器。
- binary先精确核算字节数并预留最终字符串；JSON按真实UTF-8字节增量检查额度并写入最终正文，使用有界的数值/单记录临时片段，
  不为精确预估长度把所有数值转文本两遍。不得为调用dump构造全量JSON结果树后再复制一份正文。
- 现成且符合合同的JSON文本可以直接移动交付；Plugin/Platform/BFF不再次parse、改名、包装或dump。
- 求解前后、编码批次及发布边界检查停止/期限；原核中自然返回。任何失败/超限/取消丢弃整个未发布正文。
- Runtime等待真实执行退出后，按首次停止绝对期限排空Executor与快照；失败保留整代，干净重启构造新实例。
- 256MiB限制针对每种格式实际正文字节，JSON展开超额不截断、不自动切binary；仍沿现有错误映射失败。
- 输入发布60MiB、HTTP应用及框架接收4MiB上限不因格式改造扩大；这些不是进程RSS硬上限。

### AcousticResultFormat.h的具体整改

保留必要的业务记录与纯值；删除旧ResultHeader/线上目录结构、magic、哨兵/全局flags和通用目录状态机。
格式遍历细节归对应codec内部；同一种固定记录只有一份字段顺序供const读写共用，编码宽度编译期推导/校核，
保留独立外部字节夹具，避免编码和解码同时改错后自测通过。科学默认缺失值与单位在类型旁可见。
不通过直接sizeof/memcpy结构体、删除科学字段、按行数拆文件或新增Manager/Session/Factory来“精简”。

## 8. 涉及模块与文件边界

| 范围 | 修改目的 |
|---|---|
| contracts/PluginContract与相关调用值 | 单operation的输出能力集合/默认值，与本次选择编码分别表达；保持值目标无生命周期依赖 |
| platform/api的HttpTypes、HttpServer、HttpGateway | 解析Accept、校验公开能力，传递输出期望；统一/calculate，真实Content-Type |
| platform/job与node根选择 | 接纳前冻结具体操作/输出编码，预算/版本/容量规则保持；避免6参数函数 |
| contracts/protocol与transport codec的受影响部分 | 核对/传递能力集合及已选编码；已有字段足够则复用，必要字段变化扩大相应消费者验证 |
| plugins/framework登记与执行适配 | 发布真实多输出能力，Runtime以本次绑定编码交付；不解析或生成声学正文 |
| plugins/FastAcoustic的Plugin/Main/Executor | 发布一个calculate操作的两种输出能力，私有格式选项，共用求解和池；inspect按真实能力输出 |
| AcousticResultFormat/Codec及必要私有JSON writer | 删除描述层；固定记录映射唯一；binary codec不依赖JSON、原核或框架 |
| resources/fastaf外围TL入口 | 仅复用，数学公式、输入解析和线程机制不改 |
| CMake、构建元数据、依赖门禁 | 两种profile替代正文magic声明；仅注册有真实职责的源，C++20/17边界保持 |
| DCP Python/C++/Postman/打包消费者 | 同一路径的两种Accept、请求关联binary与独立JSON、MIME/停止/额度/原子保存 |
| dcp-client BFF与界面 | 格式选择映射到Accept；原文和MIME透传；请求快照、有界预览、关联下载、mock和simulation |
| 现行架构/协议/参考/README/verification | 随实施更新单接口选择及双表示合同，历史证据不改写 |

Model ABI与静态身份Schema12不因格式选择改变。公共合同和RPC的实际修改清单在P0逐项列出，不以“只改一个HTTP头”代替影响分析。

## 9. 消费者关联、展示与下载

- C++五参数DcpFastAcoustic适配继续走TL binary，尺寸依据实际请求/profile，完整验证后才原子回填；复用Global原HTTP桥，不调用其有损JSON解释函数。
- Python/C++完整消费者明确支持binary(request,bytes)与json(bytes)，两条入口不做magic探测/失败后猜另一格式。
- binary下载/落盘采用**单个标准TAR关联包**，内含`result.bin`与`request.json`；后者记录实际发送的请求、operation和本地固定profile，例如acoustic_raw_v1。
  HTTP响应仍是裸二进制，关联包仅用于离线交付，不是第三种线上结果格式，也不伪装成HTTP实际执行回执。
- 两个成员全部写妥后才发布一个归档文件；CLI以同目录临时文件整体原子替换，任一写入或发布失败不得报告成功或留下旧正文配新请求。
  浏览器生成包含同一提交快照的单一Blob，只发起一次下载，不以两次独立下载承诺一致提交，也不承诺控制用户最终磁盘保存。
- CLI复用Python标准库tarfile；浏览器只需支持两个固定成员、已知长度、不压缩的标准TAR写出，不新增通用归档框架或运行依赖。
  用标准归档工具/独立Python tarfile消费者验证产物；不依靠自写读写器往返自证。C++直接回填路径不要求引入归档库。
- 提交时冻结正文、格式、Accept、operation与本地关联名；响应归属、展示、下载都使用该快照，不能读用户随后编辑的输入。
- JSON下载保留原始`.json`正文，不要求附请求才能解析；请求可按业务追溯需要另外保存。
- BFF在同一路径转发本次Accept，继续逐字节透传并保留上游MIME；前端先检查HTTP状态/MIME，再选择对应解释器，不强制按用户所选项解释错误响应。
- 预览对binary/JSON均设置节点、数组项、记录及深度上限。现有JsonTree递归创建全部节点的问题只在本次实际展示路径收敛：
  未展开分支不递归分配，超出预览范围保留完整原始下载，不静默截断下载数据。
- 专用TL示例既有显式轴限制可以保留并注明；完整codec必须覆盖原核合法缺省轴输入，不把示例限制变成服务限制。

## 10. 分阶段实施、依赖与阶段验收

| 阶段 | 依赖 | 工作与阶段产物 | 必须形成的可验证行为 |
|---|---|---|---|
| P0 冻结合同与完整影响 | 无 | 当前dirty基线；一个calculate的能力集合/默认值/Accept规则/本次选择传递；11类型字节表、JSON字段与独立夹具、关联包发布规则 | 单接口方案无表达缺口；能力声明与已选编码不混用；每字段有保留理由，旧证据不覆盖 |
| P1 输出选择与执行选择闭环 | P0 | HTTP→Job→Node→执行绑定/Runtime/必要RPC适配；用测试插件验证同一操作支持JSON/Binary | 同URL两种Accept返回正确MIME；406/default、明确选择及多值/参数拒绝、版本/容量/错误回执完整；Model单输出与旧默认行为保持 |
| P2 紧凑binary全链路 | P0、P1 | 删除48/32层；固定记录映射；Executor直接写出；同步DCP消费者/包断言/现行文档 | TL恰好120B；全部模式/组合、停止和额度失败；无旧生产分支或全量列 |
| P3 JSON全链路 | P0、P1；共享P2提取规则 | 薄JSON writer，calculate选择JSON，示例/Postman、发现/inspect一致 | 无原请求可结构解析；同快照与binary数值/有效性一致；无二次求解或全量DOM |
| P4 客户端联动 | 可先按P0做mock，真实依赖P2/P3 | 同URL传Accept，两格式预览/下载、提交快照、关联包、mock/simulation、npm verify | 编辑不污染旧结果；标准归档可读；真实两表示、错误MIME/取消/超额可验证 |
| P5 综合与性能 | P1～P4 | 两配置、三拓扑、外部桥、包/依赖门禁、扩展合同/transport/framework的定向测试及ASan，三轮性能 | 新合同全链路有证据；失败原日志保留；未覆盖环境明确；不部署发布 |

每阶段同步实现、调用者、必要测试和现行文档；旧格式结果不作为新格式通过证据。
可按冻结合同并行修改独立消费者，同一文件单一维护者，最终统一构建/验证。

## 11. 详细验证矩阵

### 合同、科学数值与边界

- 13模式默认、4个既有别名、显式选择完全替换；binary/json结果集合相同，非法ResultParts与ResultFormat均在求解前失败。
- 单频首源TL/阵列合成、宽带原聚合/加权规则；多源/频复场、阵元权重、HFM事件、到达/本征轨迹、碰撞/实际coordinates。
- 自动NumRays=0；缺省轴11×10与freq=100；单元素频率列表；ElementDepths覆盖ElementCount/SrcDepth；实际归一化权重与单位。
- 独立手工固定字节，端序、大小端读取、未对齐字段、NaN/Inf/signed-zero、复数实虚顺序；不靠生产codec自我往返代替科学对照。
- JSON全部选中类型独立读取；严格JSON解析；非有限token及TL有限性；不将高于160的合法TL截断，不将null替换为160。
- 未选择、Available空、NotComputed、NotRetained分开；无相位、无效介质、HFM频率索引、普通事件-1、Eigen关联与截断未知事实一致。
- 末端截断、尾随字节、u32终点倒序/越界、乘加溢出、未知status、错误形状；在分配前拒绝非法大小。
- 精确结果额度与少1字节，JSON按UTF-8字节计费；保留超过旧400万TL值但不超总字节的合同用例；不以空测试选择计通过。

### 路由、生命周期与完整交付

- 同一calculate操作的两种输出能力登记/发现/inspect/verify；Accept选择前后绑定一致；能力不满足406，容量不足/停止沿原分类，不跨版本或静默改格式。
- 保留/calculate默认选择及单输出Model调用；输入编码不匹配415，输出Accept不满足406；缺省/*/*、明确选择、空值/多值/参数/其他通配拒绝及两种成功MIME与原错误合同。
- 一次调用一次run；binary+JSON并发共享同一池和总活动额度；请求独立组排空、构造部分失败、正常完成、异常、编码中途取消/期限。
- 编码失败不交付部分正文；真实执行退出后Drain；首次停止期限、停止幂等、新代实际合法求解恢复。
- Content-Length/chunked完整接收、唯一分帧、总期限、原子文件替换及C++输出回填；不因响应丢失重试/改格式重算。
- combined、control_execution、multi_node三拓扑均覆盖同接口两种Accept及真实大正文；外部Global桥模拟边界和两拓扑，Global源码摘要不变。
- 关联包第二成员写入、单文件发布失败、覆盖旧归档和编辑器变更回归：失败保留旧完整归档，不出现旧正文配新请求；标准工具能独立读出正确两成员。
- 客户端mock、Postman normal/slow模拟和真实DCP分别记录，不能以mock通过声称真实服务已验证。

### 结构验收

- 公共框架/RPC仅按第3节最小能力/选择表达调整；Model ABI/原核公式及线程机制无改动；新增HTTP输出选择/能力与执行选择合同仅在本计划声明范围。
- codec不包含原核、框架或JSON头；JSON序列化位于声学边界，科学提取规则唯一；没有全量通用列/全量结果JSON DOM。
- 记录的const/可变顺序清单不重复、宽度有编译期校核、科学默认值与单位就地可理解。
- 实际结果不含旧magic/包头/目录/运行统计；构建元数据不再宣称正文含DAR1 magic。

## 12. 构建与测试执行入口（实施后运行）

以下命令是执行计划，**本轮未运行构建或测试**。先`--list`核对新/旧目标，新增脚本必须通过dcp_add_script_test登记。
源码工作区为 /home/ss/workspace/dcp，客户端为 D:\workspace\dcp-client。

```bash
DCP_BUILD_JOBS=2 ./scripts/build.sh debug
DCP_BUILD_JOBS=2 ./scripts/build.sh release

# P1涉及的真实既有目标名已通过ctest -N只读核对。
python3 -B scripts/run_tests.py debug --suite platform \
  --regex '(api_route|api_server|api_service|job_service|node_directory|node_service)' --list
python3 -B scripts/run_tests.py debug --suite platform \
  --regex '(api_route|api_server|api_service|job_service|node_directory|node_service)' -- --output-on-failure -j 2
python3 -B scripts/run_tests.py release --suite platform \
  --regex '(api_route|api_server|api_service|job_service|node_directory|node_service)' -- --output-on-failure -j 2

python3 -B scripts/run_tests.py debug --suite fast_acoustic -- --output-on-failure -j 2
python3 -B scripts/run_tests.py release --suite fast_acoustic -- --output-on-failure -j 2
# 公共能力/选择合同变更覆盖合同、登记/Runtime、传输及Model单输出消费者。
python3 -B scripts/run_tests.py debug --suite contracts --suite plugin_framework --suite transport --suite model -- --output-on-failure -j 2
python3 -B scripts/run_tests.py release --suite contracts --suite plugin_framework --suite transport --suite model -- --output-on-failure -j 2

python3 -B scripts/run_tests.py debug --suite scripts \
  --regex '(package_install|component_packages|target_dependencies|acoustic_format_benchmark)' -- --output-on-failure -j 1
python3 -B scripts/run_tests.py release --suite scripts \
  --regex '(package_install|component_packages|target_dependencies|acoustic_format_benchmark)' -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release

# 独立外部桥，JSON_INCLUDE从当前正式编译数据库取得，证据目录必须尚不存在。
# 先赋值实际的JSON_INCLUDE；taskRun仅用作本轮唯一证据后缀。
taskRun="$(TZ=Asia/Shanghai date +%Y%m%dT%H%M%S)"
python3 -B test/FastAcoustic/system/run_external_acoustic_tests.py \
  --global-root /home/ss/workspace/Global/models/fastAfModel \
  --json-include "$JSON_INCLUDE" --build-dir build/release \
  --output "build/verification/acoustic-two-format-external-${taskRun}"

# 现有独立ASan/UBSan树先重新配置，再重编受影响目标，不运行旧二进制作证据。
python3 -B scripts/build/cache_lease.py --run build/asan -- cmake -S . -B build/asan
python3 -B scripts/build/cache_lease.py --run build/asan -- cmake --build build/asan -j2 --target \
  dcp_fast_acoustic_result_codec_test dcp_fast_acoustic_full_result_test \
  dcp_fast_acoustic_executor_test dcp_platform_api_route_test \
  dcp_platform_api_service_test dcp_platform_job_service_test dcp_platform_node_directory_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS="suppressions=$PWD/test/sanitizers/BrpcLeak.supp:print_suppressions=1" \
python3 -B scripts/build/cache_lease.py --run build/asan -- ctest --test-dir build/asan --output-on-failure -j1 \
  -R '^dcp_(fast_acoustic_(result_codec|full_result|executor)|platform_(api_(route|service)|job_service|node_directory))_test$'
```

底层CMake/CTest和性能编译运行按scripts/build/cache_lease.py获取缓存读租约；独立命令本身不代表实际通过。
格式与tidy只覆盖涉及的手写文件；外部桥使用真实compile_commands.json追加分析，不扩大至外部算法全文格式化。
固定端口被占用时使用独立user/net命名空间及独立临时数据，不停止已有服务；未满足环境前提的验证明确记未覆盖。

客户端在D:\workspace\dcp-client执行：

```text
npm run verify
```

再复用既有Postman normal/slow simulation定义与verify-calculate.ts，先运行模拟，后对隔离DCP真实地址运行：

```text
node postman/verify-calculate.ts real <隔离DCP地址> [请求文件]
```

必须先迁移上述verifier以覆盖同URL的两种Accept，保留成员日志、实际端口/退出码和覆盖范围；同时检查浏览器格式切换、有界预览及编辑后旧结果下载。

## 13. 性能与内存验收

- 冻结BTL1旧快速路径、BAC1相同集合路径及本轮修改前DAR1源码/参数/夹具；历史性能报告不覆盖。
- 至少三种相同逻辑样本：3×5 TL；512×512 binary64 TL（2MiB）；同TL+复场+坐标，另补事件/到达等逐记录样本。
- binary与旧BTL1/BAC1相同校验和回填目标比较；JSON对同一原核快照/合成数值编码，单列其文本表示成本。
- 分别测请求解释/上下文建立、结果整理、编码、解码、回填以及端到端；不能把binary新增请求解析成本移出总耗时后宣称提速。
- 受控CPU、相同Release优化、至少16次预热，三轮交错、每路径每轮不少于200个大样本；小样本单列固定开销。
- 每阶段p50/p95、正文UTF-8或二进制字节数、独立进程峰值RSS与样本量都记录；RSS说明同时存活的输入/前后正文/回填/采样，不能外推生产RSS硬限。
- binary的>=1MiB TL吞吐路径按原门槛：同阶段同分位至少两轮稳定退化>5%不验收，p50和p95都检查；单轮回退保留。
- JSON不套用与BTL1相同的5%目标；其硬边界是正确性、实际256MiB额度、执行期限与无全量中转。必须披露数值/特殊值转换、字节数及内存成本，不能宣称与binary等价吞吐。
- 不把少返回结果、删科学字段、降低校验或隐藏准备阶段计作收益；编码器与生产分块/单记录写法保持一致。
- 性能工具的空选择、缺配对、过期产物、p50/p95两轮失败/单轮保留、1MiB边界都由脚本合同验证。

## 14. 风险、前置条件与交付记录

| 风险/限制 | 处理与完成证据 |
|---|---|
| 当前单operation仅能固定一种输出 | 按第3节调整能力声明与调用前选择；不增加calculate_json，不以插件内分支绕过冻结编码 |
| binary依赖请求和profile，相同形状错配无法自行发现 | 提交时冻结实际请求，以单个标准关联包一致发布；明确不承诺正文自行验身份 |
| 原核实际源/角/频数量与请求字面值可能不同 | 保留必要局部实际数量，直接原核对照；不复制科学算法到各客户端 |
| JSON NaN/复数/有效性丢失 | 严格数值token合同、唯一科学提取入口、同快照两格式对照 |
| JSON展开超额或内存上升 | 增量有界序列化、真实字节预算与deadline，原子失败；记录RSS，不新增DOM估算策略 |
| 两种格式意外建立两套线程/容量 | 同一Executor/池/全局活动边界，并发及干净重启测试 |
| BFF重编码或前端无界展开 | 字节级透传断言、真实MIME、节点/数组/深度上限和完整原始下载 |
| 既有衰减单位说明与原核不符（P2） | 原核未知AttnUnit字符串回退dB/lambda；更正现行说明，不改科学/输入解析。严格拒绝需另立变更及数值回归 |
| 未提交改动很多，旧证据容易被覆盖 | 实施前记录摘要和逐文件备份，只改范围内文件，证据使用新的唯一批次目录 |

交付需给出：实际命令、退出码、非空测试选择、源码/工具链/输入摘要、独立夹具、科学/并发/停止证据、两配置/拓扑/消费者结果、
两格式性能逐轮表、失败及复验记录、未覆盖环境（如aarch64、GCC13全依赖、跨机网络、正式Global业务链）以及剩余事项。

执行状态（2026-11-02）：P0～P5实现及当前环境可执行验收完成。最终行为、实际命令、初始失败与复验、三轮性能和未覆盖环境详见docs/verification.md的“单接口双表示与紧凑结果最终验收”。源码/独立夹具/最终结果位于build/verification/acoustic-two-format-20261102T112208Z；最终性能只认performance-final批次，旧报告不覆盖。浏览器实点因宿主0x80070001未覆盖，明确保留环境限制；无其余实现待办。不部署、不发布、不提交。

---

## 历史方案原文（只供追溯，不作为当前实施合同或新格式通过证据）

# 声学职责与DAR1实施计划

日期：2026-11-02。用户批准的实现范围：DCP声学接入、统一固定多结果、DCP与dcp-client直接消费者。
非目标：数值公式/顺序、原核线程机制、公共框架/HTTP/RPC、Model ABI、Global正式调用、部署发布。

- [x] 冻结843b2b4f旧源码、产物和真实Release编译参数，基线证据build/verification/dar1-20261102。
- [x] 固定48字节头、32字节目录、11种专用产物、ResultParts/default矩阵和独立跨语言字节夹具。
- [x] 替换生产链：Plugin一次解析、Executor复用池/局部原核/同步直接编码、TL唯一数学入口。
- [x] 同步Python/C++、Postman四脚本、打包验收和dcp-client；不保留BTL1/BAC1生产回退。
- [x] Debug/Release、三拓扑、外部桥、组件包、依赖门禁、定向ASan与客户端验证。
- [x] 相同数据基线对照，>=1MiB TL三轮交错p50/p95，至少两轮>5%退化不验收。

默认主要结果；ResultParts显式集合完全替换，coordinates仅按需，256MiB总额度取消旧4M限制。
每阶段保留实现、调用者、文档和实际验证证据。旧历史采集件及历史验证不改写。
现行协议见prepared-field-protocol.md；本历史方案的旧字段表可由`git show b89bf3d9:docs/dar1-layout.json`读取。完成证据进入verification.md。

2026-11-02 联合验收：正式两配置各12/12；编码中途取消/期限与新代合法求解另做最小复验；
定向ASan/UBSan六目标通过。外部桥协议17项+两拓扑各13场景，组件包/安装包、依赖门禁、
客户端npm verify、Postman模拟及Windows客户端到真实WSL DCP均通过。性能门槛按不少于1MiB、p50/p95各阶段至少两轮稳定退化判定，最终通过；
小样例固定开销和单轮p95回退单列，不宣称全面提速。
最终性能证据：build/verification/dar1-20261102/performance-production/results.md；
完整命令、结果与未覆盖环境：verification.md 的 2026-11-02 节。剩余实现事项：无。


## 2026-11-02 请求关联的精简结果（用户纠正后的现行任务）

目标：删除48字节包头、32字节目录及可由请求/固定规则推导的字段。请求必须与二进制结果关联保存。
不兼容此前未发布DAR1描述层；DAR1是合同名称，正文没有magic/版本/模式/选择列表/总长度/统计。
数值公式、一次求解、线程池及公共框架保持原约束。

固定顺序仍按tl/source_fields/array_field/rays/eigen_rays/arrivals/events/broadband_intensity/array_weights/collisions/coordinates，
只写本次选择的结果。默认选择和非法选择规则不变，解码由原请求得到选择集合及接收网格。
所有数值小端；总结果仍<=256MiB。无尾随字节、溢出、截断、未知可用性标记；TL必须有限。

精简正文：
- tl：f64[depth*range]，不含额外字段；3x5=120字节。
- broadband_intensity：f32[depth*range]。
- source_fields：status:u8；可用时sourceCount:u32、frequencyCount:u32，随后f32实/虚对[freq][source][depth][range]。
- array_field：status:u8；可用时f32实/虚对[depth][range]。
- array_weights：status:u8；可用时frequencyCount:u32；每频率elementCount:u32+ArrayWeight[elementCount]。
- rays/eigen_rays：groupCount:u32，RayDescriptor[groupCount]，offsets:u32[groupCount+1]，RayPoint[offsets末项]。
- arrivals：groupCount:u32，offsets:u32[groupCount+1]，Arrival[offsets末项]；groups为源/深度/距离顺序，必须能被网格点数整除。
- events/collisions：groupCount:u32，offsets:u32[groupCount+1]，Event或Collision[offsets末项]。
- coordinates：source/depth/range/angle/frequency五个u32数量，再依次六组f64数组：sourceDepths、receiverDepths、receiverRanges、launchAngles、frequencies、weights；weights长度等于frequencyCount。

status只用于三种可能不可用的可选结果，0=Available、1=NotComputed、2=NotRetained；不可用后无正文。
offsets首0、单调，末项即记录数，所有固定记录字段与单位保持。取消最大预分配容量/保留零字段等执行信息。
无相位、Eigen关联未留存、Arrivals截断未知、事件体积损失未计算由模式及既有科学规则解释，不再逐段传flag。
连续源场合并为一个结果，不为每声源/频率追加目录；源/频率维数是原核实际形状，留在该结果内部。

实施与验证：
- [ ] C++格式/codec/Executor及直接科学、停止、容量回归；固定记录去掉const/mutable两套顺序清单。
- [ ] DCP Python/C++、四个Postman脚本、独立字节夹具、dcp-client同步；原请求成为解码必需参数。
- [ ] 正式两配置、三HTTP拓扑、外部桥、包/依赖门禁、定向ASan、客户端模拟及真实连接。
- [ ] 重新测量同数据纯TL及多结果；旧三轮结果保留作历史证据，不算当前格式通过。
