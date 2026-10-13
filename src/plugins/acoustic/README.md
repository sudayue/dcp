# 完整声学插件

一个 `dcp.acoustic` 发布提供 `calculate`（Workflow/Public）和 `solve_section`（Compute/Internal）。
完整生产入口只接受根对象 `{plan, task}`，成功结果是 `AcousticPayload.version=2` 中完整的 `CalculationResult`。
`plan` 保存原来源选择、有序方向及有序工况，`task` 保存原任务参数。
旧 flat 请求不进入该生产链；纯物理准备与 generic CF 能力仍可通过独立模块消费者使用。
请求和原格式部署前提见 [示例说明](../../../examples/acoustic/README.md)。

公开入口为 `include/acoustic_plugin/AcousticPlugin.h`。
`AcousticDescriptor` 形成发布描述，`CreateAcousticPlugin` 按启用操作交付独占执行器和可选工作流；
`ValidateAcousticConfiguration` 与工厂使用同一配置规则。仅启用 `solve_section` 不要求环境文件。
实例的 `enabled_operations` 可以启用任一子集。`inspect` 输出发布，`verify` 核验静态身份，
`describe_config` 核验实例配置，不启动监听或计算。具体程序位于 `src/AcousticMain.cpp`。

私有目标 `dcp_acoustic_execution` 包含装配、拥有型 JSON 输入、工况、计划、数据目录、准备会话及叶执行器。
`AcousticInput` 集中执行原必要路径、数值字符串、整组默认、观测与角色规则；`CalculationJson` 仅适配根 JSON 边界。
`AcousticWorkflow` 校验调用并创建一次 `CalculationSession`，不重复实现原参数规则。
`AcousticCase` 管理每个方向/角色的未准备、预期远端、完整结果三个槽状态。
数据读取与运行生命周期留在插件；物理准备、求解和场运算消费 `dcp_acoustic_core`，
v2 值编码消费独立 `dcp_acoustic_codec`，数值模块不接收文件、JSON、宿主或完整计算计划。

每次会话按原工况顺序完成 `case × direction × role`。
ACT/MIX（`calType` 4/5）先 RX=`targetDepth`、后 TX=`sonarDepth`，其他单角色实际使用 `targetDepth`，方向不反转。
ACT/MIX 总是计算；其他工况只有 FAST（`acType` 0）计算。
完整 `AcousticParamsData` 只显式覆盖 Thorp/Franc_Garr；None 或未知文本保留原 Thorp 初始化。
必要路径缺失采用整组原默认，有效开角仍为起始角+0.1、结束角−0.1；`modelCode` 不参与调度。
观测只在 ACT/MIX 应用。阵列模式1/2为5/18元、间距2.54米，并显式覆盖为 Coherent。
最终角色深度确定后安装实际阵元；六位小数在原物理输入边界真实赋回，不靠结果格式化模拟。

起点判定用观测修正后、物理量化前第一方向原值。
起点声速为 NaN 或源深严格大于水深时，该角色所有方向本地生成70层、160 dB、显示阈值160。
有限零起点水深且沿程正最大水深、源深0/负值/等于水深继续按原规则准备与求解。
只有实际传播角色才检查 TL 模式；本地场不发布 `effectiveSolver`，也不生成执行回执。
NOT_CALCULATED 保留全部方向及索引，data/minimum 缺失，显示阈值首方向160、其余0，无角色摘要或回执。
取消、期限、读取、资源和通信失败不会变成填充或未计算成功。

同一方向只读一次拥有环境，两角色全部准备、核验及编码成功才允许派发第一角色。
远端成功必须匹配真实发布/操作/实例、protobuf 编码、工况/方向/角色三元键及纯物理 Source、SolverSettings、轴、shape和preparation。
每个角色只接管一次。两角色按索引算术平均，沿用 TX 实际轴，RX 不足尾部为160；
各方向裁到原公共层数，首项0保留后项实际range及空depth/loss。
`minimum` 对应交付矩阵；显示阈值与每角色摘要保存裁剪前语义，不把裁剪后的值冒充原统计。
仅真实求解角色产生 `ExecutionRecord`，记录实际实现与实例，没有伪造 task ID。

每工况 Plan 与 Preparer 存于地址稳定的独占对象，全部冻结身份保留到最终编码及交付前复核。
原格式 `SectionEnvironmentSession` 先冻结全部方向小采样和来源选择，再惰性读取当前方向大矩阵。
任一确认方向区域越界，整组使用全球声速；淘汰区域及已存在的潜在全球回退文件仍参与身份检查，
但物理来源只报告真正读取的声速、地形和三材料。重复方向保留独立索引。
读取前后、编码/派发、接收及最终交付都检查身份；前工况完成后其 Preparer 仍保活。
首错保留完整 code/message/diagnostics/externalCode，另外汇总其他在途结果的 `executionMayContinue`。
只有全部工况完整、全部身份复核和完整编码成功才能交付根结果。

`case_timeout` 默认100000毫秒，从该工况首次准备起累计，涵盖规划、准备、窗口等待、消费与合成。
每次准备完成返回剩余毫秒，框架私有 Runtime 锚点继续扣除准备返回后的窗口等待，并与父期限取最小值。
不足1毫秒返回 Timeout，不把0冒充缺省；公共 ExecutionCall/Proto 不存本地时钟。
已完成前工况不因旧期限在后工况期间过期；最后工况承担完整根编码及交付复核，单工况同样检查编码前后。
父停止和全部文件身份始终检查。

输入预算默认64MiB，结果峰值默认256MiB，窗口最多4；配置和宿主限制取较小值。
根正文解析前按 `capacity()+1` 限幅，接收及算法正文两份容量与规范化值分别计费。
原格式全方向规划受剩余输入预算与16MiB中的较小值约束，并累计所有仍保活规划。
环境读取、准备、原点扩列、角色复制预留四份；编码容量上界为两份环境预留，
窗口每项覆盖body、Read缓冲、packet与排队四份，故额外预留 `8 × window` 份环境。
结果账本包含已完成结果、当前全部角色、合成与最终编码；解码permit包含当前接收及返回值，
其余 `window−1` 接收另计。所有实际数组、容器和字符串按 capacity（字符串含终止符）复核，裁剪不视为释放容量。
TaskStream尾部由实际帧上界、窗口、1MiB chunk及两个chunk队列推导，另计Read和packet，不使用无来源的固定尾部数字。
最终编码先按剩余结果permit限幅，再核实际capacity。

`solve_section` 解码和数值计算共用独立总工作额度，默认256MiB，可用 `solver_work_size`（字节）配置。
0及溢出配置拒绝。收到的正文capacity、保活preparation/source摘要、数值Reserve、结果场和编码同时存活时都计费。
数值Reserve已含decoded物理数组；插件只扣其看不到的正文和摘要，避免重复扣同一份数组。
编码分配前先取剩余permit，并同时服从32MiB叶结果及宿主结果上限；容量失败为 Unavailable。
JSON输入16MiB、叶输入64MiB、叶结果32MiB、完整结果256MiB帧上限独立于峰值工作预算。

`datasets` 的 path、resource_root 相对配置文件；可用 `source_path` 精确登记原部署选择身份。
生产 plan 目录只接受明确的原格式布局与完整家族：

| layout | 固定变量、类型、维序 | 规则 |
| --- | --- | --- |
| GlobalSoundSpeed | `sp_array`，NC_DOUBLE(depth,lat,lon) | 原首NaN与首层1500 m/s规则 |
| RegionalSoundSpeed | `SVEL`，NC_FLOAT(DEPTH,LAT,LON) | 原首负值/NaN；确认越界整组回退 |
| GebcoElevation | `elevation`，NC_SHORT(lat,lon) | 高程大于−10米归零，其余转正水深 |

原声速登记要求 `resource_root`、`calendar_month`（1..12）；月份优先来自原选择身份的sp_N/区域文件名，
无法解析时用服务器声明，`plan.calMonth` 不改选材料。三材料从根下 SSS、SSA-Recalculate、SD 家族读取，ALPHA按原最近频档选取。
材料 NaN 仅在原工况装配处替代1600/0.5/1.8，剪切参数为0；不改写 generic 显式材料或读取初始缓冲。
原格式不允许覆盖变量名，timeIndex只能0，原格式与CF登记不能混配。
当前用户配置示例保留 DirectSoundSpeed/GEBCO 路径；generic CF读取/采样/Prepare能力继续保留，
该配置不能直接执行原plan生产入口，原资源部署前提见示例说明。

插件单元与集成回归覆盖输入默认、角色、两角色准备、身份变更、乱序/重复关联、首错、容量、取消、期限及原场合成。
`test/plugins/acoustic/system/test_calculation_http.py` 通过三种真实拓扑消费完整v2结果和回执，并验证大正文与正常排空。
其原格式夹具工具只生成测试资源，普通结果消费者只使用protobuf与JSON。
独立物理消费者仍对照冻结原参考；科学 Expected 不重新录制。阶段完成和实际命令结果以统一验证证据为准。
