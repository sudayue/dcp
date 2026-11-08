# 声学结果协议：CBOR

DCP/内置插件版本2.0.0、RPC18、声学schema2一次替换旧`acoustic_raw_v1`。
`POST /api/dcp/v4/plugins/dcp.acoustic/calculate`请求继续为原物理JSON，`Content-Type: application/json`；
唯一成功编码为`application/cbor`，profile为`acoustic_cbor_v1`，响应带`Vary: Accept`。
缺省Accept或单个`*/*`返回CBOR；明确`application/json`、`application/octet-stream`等不支持的结果类型
在进入算法前返回406。只接受单一媒体类型，首尾空白和大小写兼容；空值、多值、q等参数和其他通配拒绝。
失败继续使用平台JSON错误合同；Model的JSON能力保持。

## 请求选择与可用性

`ResultFormat`已删除，出现时返回400。`ResultParts`缺失采用下表；提供时必须为非空、无重复的已知字符串数组，
完全替换默认集合。未知名称、错误类型和模式不支持的结果返回400。这些规则仅由算法输出入口维护。
插件解析一次JSON并适配线程额度，不增加物理字段、范围或有限性校验；物理规则由调用端和算法原核负责。
实际shape、频率和声源数量取成功解析的原核，不重新解析接收网格。

| 模式 | 缺省结果 |
| --- | --- |
| Coherent / Incoherent / SemiCoherent，单频 | tl |
| 上述模式，多频 | broadband_intensity |
| CoherentReverb / IncoherentReverb / SemiCoherentReverb | tl, events |
| Ray / LightRay | rays |
| ReverbRay / HfmReverb | events |
| Arrivals | arrivals |
| EigenRay | eigen_rays |
| EigenArrivals | arrivals, eigen_rays |

保留LightweightRay、HFMReverb、EigenRayArrivals、ArrivalsEigenRay别名，正文runType使用规范名。
C/I/S可选择source_fields、array_field、array_weights；单频可选择collisions，显式开启既有采集器。
所有模式允许coordinates。选择不切换求解模式、不重新求解。TL仍为单频首声源或合成阵场dB矩阵；
宽带保留原有跨源聚合和频率加权声强，不新增宽带TL、事件或到达。

## CBOR根对象与数值表示

```text
{
  format: "acoustic_cbor_v1",
  runType: "Coherent",
  parts: {
    tl: {status: "available", shape: [3, 5], values: 86(h'...120 bytes...')},
    array_field: {status: "not_computed"}
  }
}
```

这里只展示CBOR诊断记法，线上为标准CBOR二进制，不是JSON字符串。
未选择的结果不出现在parts；已选择的每个结果均有status：`available`、`not_computed`、`not_retained`。
不可用对象仅有status，不用零数组伪造。非阵列逐频场未留存为not_retained；阵列关闭时阵场/权值为not_computed。

数值载荷使用[RFC8746 typed arrays](https://www.rfc-editor.org/rfc/rfc8746.html)：

| 类型 | 标签 | 字节表示 |
| --- | --- | --- |
| uint8 | 64 | 单字节 |
| uint32 | 70 | 小端4字节 |
| int32 | 78 | 小端4字节 |
| float32 | 85 | 小端IEEE754，4字节 |
| float64 | 86 | 小端IEEE754，8字节 |

定长map/array/text/byte string，不复制C++结构体布局。普通shape/count使用CBOR非负整数。
NaN、signed zero和原科学精度保留；TL为原有有限dB值。浮点标签不能与大端/Clamped标签混用。

| 结果 | 可用对象的数据字段及顺序含义 |
| --- | --- |
| tl | shape `[depth,range]`，values float64，depth-major |
| broadband_intensity | shape `[depth,range]`，values float32，原加权聚合平均声强 |
| source_fields | shape `[frequency,source,depth,range,2]`，单个float32 values，末维real/imag；phaseAvailable布尔 |
| array_field | shape `[depth,range,2]`，float32 values，real/imag；phaseAvailable布尔 |
| coordinates | sourceDepths、receiverDepths、receiverRanges、launchAngles、frequencies、weights六个float64数组；最后两者等长 |
| rays | sourceCount实际源数；descriptorBlocks（sourceIndex、angleIndex、launchAngleDeg）；pointBlocks；groupEnds每条声线累计点终点 |
| eigen_rays | descriptorBlocks仅launchAngleDeg；pointBlocks；groupEnds；不伪造未留存的来源/角索引 |
| arrivals | shape `[source,depth,range]`；blocks；groupEnds按源→深度→距离的接收单元累计终点 |
| events | blocks；groupEnds，保留原核组序及组内追加序，不全局重排时间 |
| collisions | blocks；groupEnds，默认不采集 |
| array_weights | blocks；groupEnds按频率分组，使用实际阵元数量 |

宽带等效阵场为sqrt(meanIntensity)+0i，不具物理相位，phaseAvailable=false；其余相位沿用原求解模式语义。
source_fields值顺序与shape一致，不为每个频率/声源增加目录。解码不需要请求网格参与解释。

## 命名列块与分组

记录块是`列名 → typed array`的map，字段名称、单位和精度见下节。
每个块的所有列对应同一记录区间、长度相等且最多4096条；各块连接后保持原记录顺序。
空结果的blocks为`[]`。块可跨原核分组边界，分组由groupEnds独立保存。
groupEnds为typed uint32数组的列表，每块最多4096个累计终点；起点0隐含，末终点等于记录总数，
空分组以重复终点表示。rays/eigen_rays描述符条数等于分组数，arrivals分组数等于shape乘积。

```text
collisions: {
  status: "available",
  blocks: [{numBotBnc: 78(h'...'), x1: 86(h'...'), z1: 86(h'...'),
            x2: 86(h'...'), z2: 86(h'...')}],
  groupEnds: [70(h'0200000002000000')]
}
```

该示例有两个组，累计终点为[2,2]，第二组为空；一块中的两条记录不受分组边界限制。

## 科学列名、精度与单位

下列顺序用于文档阅读；解码按列名识别，不依赖map字段排列或固定偏移。

### RayDescriptor

`sourceIndex`:i32；`angleIndex`:i32；`launchAngleDeg`:f64。

### RayPoint

`numTopBnc`:i32；`numBotBnc`:i32；`xR`:f64；`xZ`:f64；`tR`:f64；`tZ`:f64；`pR`:f64；`pZ`:f64；`qR`:f64；`qZ`:f64；`c`:f64；`amp`:f64；`phase`:f64；`tauReal`:f64；`tauImag`:f64。

### Arrival

`numTopBnc`:i32；`numBotBnc`:i32；`srcDeclAngle`:f32；`srcAzimAngle`:f32；`rcvrDeclAngle`:f32；`rcvrAzimAngle`:f32；`amplitude`:f32；`phase`:f32；`delayReal`:f64；`delayImag`:f64。

### Event

`rayId`:i32；`eventIndex`:i32；`sourceIndex`:i32；`frequencyIndex`:i32；`numTopBncBefore`:i32；`numBotBncBefore`:i32；`numTopBncAfter`:i32；`numBotBncAfter`:i32；`boundaryType`:u8；`source`:i32；`frequencyHz`:f64；`launchAngleDeg`:f64；`rangeM`:f64；`depthM`:f64；`travelTimeS`:f64；`pathLengthM`:f64；`grazingAngleDeg`:f64；`ampBefore`:f64；`ampAfter`:f64；`oneWayTLDb`:f64；`reflectionLossDb`:f64；`phaseBeforeRad`:f64；`phaseAfterRad`:f64；`incidentDirR`:f64；`incidentDirZ`:f64；`normalR`:f64；`normalZ`:f64；`tangentR`:f64；`tangentZ`:f64；`cLocalMps`:f64；`boundaryMediumValid`:u8；`boundaryCpMps`:f64；`boundaryCsMps`:f64；`boundaryRho`:f64；`rayPNorm`:f64；`rayQNorm`:f64；`rayP1`:f64；`rayP2`:f64；`rayQ1`:f64；`rayQ2`:f64。

### ArrayWeight

`depth`:f64；`amplitude`:f64；`phaseRad`:f64；`soundSpeed`:f64；`weightReal`:f64；`weightImag`:f64。

### Collision

`numBotBnc`:i32；`x1`:f64；`z1`:f64；`x2`:f64；`z2`:f64。

记录中的单位固定：反弹数/ID/索引为计数，二维位置及路径长度为 m，速度为 m/s，时间及复时间实虚部为 s，
发射/到达/掠射角为 deg，相位为 rad；声线 tR/tZ 为 s/m，方向/法向/切向为无量纲。
RayPoint 的 p/q/amp、Arrival 的 amplitude、Event 的 ampBefore/ampAfter、boundaryRho 及 rayP/rayQ 动态量沿用原核单位与归一化，不进行额外换算。
ArrayWeight 的 depth 为 m、phaseRad 为 rad、soundSpeed 为 m/s，amplitude 和 weightReal/Imag 沿用原阵元权重定义。
Collision 的 x1/z1/x2/z2 为 m。Event 的 boundaryType 为 ASCII 边界码，source 为 none=0/ray=1/tl=2。
Event.pathLengthM 保留原核 travelTime×局部声速的估计，reflectionLossDb 保留原有 20log10(ampAfter/ampBefore) 符号，
不改写成新的损失约定；体积损失未计算是固定结果合同事实。

事件未初始化的普通 frequencyIndex 编码为-1；HFM保留实际索引。boundaryMediumValid为0时介质三列写NaN，
禁止读取原核未初始化介质。保留二维到达方位角合法NaN、各科学数值位值与signed zero。
EigenArrivals不承诺到达与本征轨迹逐条对应；HFM返回事件，不新增最终混响RL或速度计算。


## 输出接口、所有权与完整交付

`resources/fastaf/FastAcousticOutput.h`声明FastAcousticCbor、输出选项和阶段统计；
FastAcoustic.h仅保留原文件/HFM/Gaussian API。dcp_fast_acoustic_core保持C++17，不链接TinyCBOR；
dcp_fast_acoustic_output保持C++17，依赖core和正式Conan tinycbor/0.6.0静态PIC包。
原核bhc_interface、bhc_output、Ray和Event不添加序列化成员。

统一入口只求解一次并借用原核结果至编码完成；同一EncodeFastAcousticCbor供快照科学比较和性能探针调用。
连续载荷直接交给库；记录每次借用最多4096条并复用小型列缓冲，不构建全量JSON DOM或全量列模型。
容量按数值载荷及块数估算，不保留逐结果精确BinarySize；TinyCBOR公开writer callback直接追加最终字符串，
同时执行结果额度和同步停止检查。回调捕获异常、以库错误退出，再在C++边界原样重抛，失败销毁局部缓冲。
跨频率原生field片段通过同一byte string的库回调同步写入，不全量展平、不手写CBOR头。

正文受256MiB和本次实际额度约束，额度不是RSS上限。checkpoint在调用线程覆盖求解前后、编码批次和返回前；
不进入求解线程，不中断已经开始的数值计算，宿主等真实退出后再退额。取消、期限、额度或编码失败不提交部分正文。
插件和Platform只移动/透传原正文，没有生产编码后解码路径，也没有raw自动回退。

独立C++读取器AcousticResultCbor只依赖TinyCBOR、STL和轻量结果标识头，不链接core、Eigen或框架；
Decode(bytes)提供借用视图，调用者保持原字节存活。Python使用cbor2==5.6.5（Python≥3.8），
客户端及Postman使用cbor-x==1.6.9。消费者校验外部正文的profile、数值标签/shape、列长、分组、截断和尾随字节；
记录使用命名typed视图，实际消费字段时核对名称与精度。基础结构通过不代表已校验每个未消费科学列的语义；
不将这些检查回灌插件或原核。

HTTP下载保留响应原字节并使用.cbor；复现请求快照继续保留。Python CLI输出.cbor及同名.request.json；
浏览器归档仍为标准TAR，成员result.cbor与request.json，profile为acoustic_cbor_v1。
独立标准CBOR科学夹具在test/FastAcoustic/reference/cbor；旧raw仅隔离保留为历史/性能基线，生产不识别。
