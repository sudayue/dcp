# 声学结果协议：紧凑二进制

统一 `POST /api/dcp/v4/plugins/dcp.acoustic/calculate`，请求正文始终是原物理JSON，
`Content-Type: application/json`。结果只支持紧凑二进制，成功响应为
`Content-Type: application/octet-stream`，并带`Vary: Accept`。
`Accept: application/json`在执行前返回406；不会额外求解或转换结果。
声学缺省Accept或单个*/*默认binary；允许首尾空白和媒体类型大小写差异。
只接受单一明确媒体类型，空值、多值、q或其他参数、其他通配、未知或操作不支持的类型均返回406。
错误仍使用平台JSON错误合同。其他插件按自己的操作默认编码，不全局强制binary。
声学插件直接持有本代 ThreadPool，并调用算法 FastAcousticBinary 求解一次、生成 binary；插件与 Platform/BFF 透传完整字节。
线上 acoustic_raw_v1 profile、11 类结果、字段顺序及宽度保持。
旧BTL1/BAC1及带48B头/32B目录的DAR1均不保留生产解码分支。

## 请求与产物

`ResultFormat` 已删除，出现该字段返回 400。`ResultParts` 缺失时采用以下默认；提供时必须是非空、
无重复的已知字符串数组，完全替换默认返回集合。错误类型、未知名称或模式不支持的产物返回 400。
请求正文在插件中只解析一次；算法侧 ReadRequestContext 解释该 DOM 的模式、网格和选择字段，
FastAcousticBinary 统一维护 ResultParts 与科学输出，不改变原物理字段、RunType 或阵列配置。
参数合法性由调用端与原核负责，插件不增加物理字段校验；算法的结果选择规则与消费者的外部正文校验继续保留。

| 模式（固定合同编号，不随binary传输） | 默认产物 |
|---|---|
| Coherent / Incoherent / SemiCoherent（1/2/3），单频 | tl |
| 上述模式，多频 | broadband_intensity |
| CoherentReverb / IncoherentReverb / SemiCoherentReverb（4/5/6） | tl, events |
| Ray / LightRay（7/8） | rays |
| ReverbRay / HfmReverb（9/10） | events |
| Arrivals（11） | arrivals |
| EigenRay（12） | eigen_rays |
| EigenArrivals（13） | arrivals, eigen_rays |

保留 LightweightRay、HFMReverb、EigenRayArrivals、ArrivalsEigenRay 别名。
C/I/S 可选择 source_fields、array_field、array_weights；单频可选择 collisions，显式启用现有采集器。
混响事件只属于对应 Reverb/HFM 模式。所有模式允许 coordinates。只选择产物，不自动切换模式或重跑。

TL 仍是单频首声源或合成阵场的 dB 矩阵，不新增逐源 TL。宽带只支持 C/I/S，保持现有跨源聚合和
频率加权声强计算；不新增宽带 TL/事件/到达。未开阵列时未留存的逐频 source_fields 返回 NotRetained，
阵列关闭时 array_field/array_weights 返回 NotComputed。宽带阵场为 sqrt(meanIntensity)+0i，无物理相位。

## 紧凑二进制 acoustic_raw_v1

约定小端；浮点IEEE754；计数/分组索引用u32，当前256MiB正文上限足以覆盖其表示范围。按字段写出，不复制C++结构体padding。
下表为固定profile，**不含类型标签、公共包头或目录**；类型、模式和接收网格来自实际提交请求。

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

## 固定科学记录

字段按顺序小端编码，不复制结构体内存。

### RayDescriptor（16字节）

`sourceIndex`:i32；`angleIndex`:i32；`launchAngleDeg`:f64。

### RayPoint（112字节）

`numTopBnc`:i32；`numBotBnc`:i32；`xR`:f64；`xZ`:f64；`tR`:f64；`tZ`:f64；`pR`:f64；`pZ`:f64；`qR`:f64；`qZ`:f64；`c`:f64；`amp`:f64；`phase`:f64；`tauReal`:f64；`tauImag`:f64。

### Arrival（48字节）

`numTopBnc`:i32；`numBotBnc`:i32；`srcDeclAngle`:f32；`srcAzimAngle`:f32；`rcvrDeclAngle`:f32；`rcvrAzimAngle`:f32；`amplitude`:f32；`phase`:f32；`delayReal`:f64；`delayImag`:f64。

### Event（270字节）

`rayId`:i32；`eventIndex`:i32；`sourceIndex`:i32；`frequencyIndex`:i32；`numTopBncBefore`:i32；`numBotBncBefore`:i32；`numTopBncAfter`:i32；`numBotBncAfter`:i32；`boundaryType`:u8；`source`:i32；`frequencyHz`:f64；`launchAngleDeg`:f64；`rangeM`:f64；`depthM`:f64；`travelTimeS`:f64；`pathLengthM`:f64；`grazingAngleDeg`:f64；`ampBefore`:f64；`ampAfter`:f64；`oneWayTLDb`:f64；`reflectionLossDb`:f64；`phaseBeforeRad`:f64；`phaseAfterRad`:f64；`incidentDirR`:f64；`incidentDirZ`:f64；`normalR`:f64；`normalZ`:f64；`tangentR`:f64；`tangentZ`:f64；`cLocalMps`:f64；`boundaryMediumValid`:u8；`boundaryCpMps`:f64；`boundaryCsMps`:f64；`boundaryRho`:f64；`rayPNorm`:f64；`rayQNorm`:f64；`rayP1`:f64；`rayP2`:f64；`rayQ1`:f64；`rayQ2`:f64。

### ArrayWeight（48字节）

`depth`:f64；`amplitude`:f64；`phaseRad`:f64；`soundSpeed`:f64；`weightReal`:f64；`weightImag`:f64。

### Collision（36字节）

`numBotBnc`:i32；`x1`:f64；`z1`:f64；`x2`:f64；`z2`:f64。

记录中的单位固定：反弹数/ID/索引为计数，二维位置及路径长度为 m，速度为 m/s，时间及复时间实虚部为 s，
发射/到达/掠射角为 deg，相位为 rad；声线 tR/tZ 为 s/m，方向/法向/切向为无量纲。
RayPoint 的 p/q/amp、Arrival 的 amplitude、Event 的 ampBefore/ampAfter、boundaryRho 及 rayP/rayQ 动态量沿用原核单位与归一化，不进行额外换算。
ArrayWeight 的 depth 为 m、phaseRad 为 rad、soundSpeed 为 m/s，amplitude 和 weightReal/Imag 沿用原阵元权重定义。
Collision 的 x1/z1/x2/z2 为 m。Event 的 boundaryType 为 ASCII 边界码，source 为 none=0/ray=1/tl=2。
Event.pathLengthM 保留原核 travelTime×局部声速的估计，reflectionLossDb 保留原有 20log10(ampAfter/ampBefore) 符号，
不改写成新的损失约定；体积损失未计算是固定binary合同事实。

事件未初始化的普通 frequencyIndex 编码为-1；HFM保留实际索引。boundaryMediumValid为0时介质三列写NaN，
禁止读取原核未初始化介质。保留二维到达方位角合法NaN、各科学数值位值与signed zero。
EigenArrivals不承诺到达与本征轨迹逐条对应；HFM返回事件，不新增最终混响RL或速度计算。

## 请求关联、保存与完整交付

binary解码必须同时持有实际发送的JSON与固定profile；不是编辑后的输入，也不是FullResultClient补ResultParts前的文件。
接收轴缺省11×10，freq缺省100Hz，RunType缺省Coherent；对象轴必须给数量，数组轴按长度。
NumRays=0的估算不在客户端重写；实际源数、声线数和记录边界由对应正文保留。
默认不附完整coordinates；需要实际坐标时显式选择。相同形状/长度的错请求无法靠裸正文自行识别。
CLI/浏览器离线保存binary为一个标准不压缩TAR，依次包含result.bin及request.json。
request.json为{profile:"acoustic_raw_v1",operation:"calculate",request:<实际请求>,rawRequest:<实际UTF-8正文>}。
CLI写同目录临时归档后整体原子替换；浏览器以同一快照创建单Blob下载。HTTP响应仍为裸binary。

算法在原核仍存活时调用 EncodeFastAcousticResult，精确计长后一次 reserve 并直接写最终正文。
科学提取和字段序列化归算法结果出口；插件只做运行适配与字节透传，没有第二套字段映射。
编码按相邻同型标量组写出，不复制结构体 padding、不建立平铺 Record、通用列或 JSON 结果。

纯格式合同位于 resources/fastaf/AcousticResultFormat.h/.cpp，命名空间为 fast_acoustic_result；
对应独立目标使用 C++17，仅依赖 STL，不依赖 core、JSON 或 framework。
AcousticResultRequest.h 用 JSON 建立关联上下文，AcousticResultWriter.h 负责算法侧小端有界写出。
独立 AcousticResultCodec 只链接 format，保留 ReadScalar、结果视图与 Decode，不包含生产 writer。
完整结果科学测试直接调用 core 并用独立 codec 校验正文；FullReference 仅调用 core 生成参考字节，均不依赖宿主或 Plugin API。
原插件 Format/Request/Serialization 三个头及六类 Record、ReadRecord/WriteRecord 接口已删除；
C++ 消费者使用算法格式头、新命名空间和 ReadScalar，Python 等线上消费者无需改变正文解释。

正文受 256 MiB 和本次实际额度约束，超额、取消或期限失败不交付部分正文。
算法接受同步 checkpoint，求解前后、编码批次及返回前在调用线程执行；宿主回调以原异常传递取消/超时。
检查点不进入求解工作线程，已开始的计算自然返回，池由宿主在真实退出后排空。
本次只调整仓库内算法维护副本与接入层，未修改 Global 正式上游。
消费者检查实际累计字节、Content-Length/chunked唯一分帧和总期限；不重试导致第二次求解。
未知status、非法分组/索引、溢出、截断、尾随字节及TL非有限值均拒绝。
固定字段机器表仍位于[dar1-layout.json](dar1-layout.json)（路径保留，正文没有DAR1 magic）。
