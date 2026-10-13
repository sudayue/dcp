# environment — 环境数据

唯一公开入口为 `include/environment/Environment.h`，只依赖 STL；环境选择、规格、采样值、来源和 Reader
在同一入口声明。DatasetSelection 不含 layout；DatasetSpec 建立路径、布局、变量和时间选择的有效值；EnvironmentReader 通过 pimpl 隐藏 NetCDF 句柄、
维度/属性、局部读取、文件身份和有界元数据缓存。SectionSampling 负责纯数值地理采样。

generic CF 入口的四种显式布局为 GEBCO elevation、直接声速 sp_array、WOA t_an 和 s_an。
缺测/缩放按存储属性处理，使用动态层数而非静态数组；实际 WOA 102 层经过消费者验证。
NetCDF API 访问串行化，各对象拥有自己的缓存；替换文件触发失效。默认填充值覆盖全部允许的数值类型，在缩放前识别；坐标轴与业务变量维度必须一一对应。
声速观测和传播环境转换由声学准备职责承担，环境模块不承担声学角色选择。
MakeDatasetSpec(layout, selection) 显式建立规格；元数据、维度、单位、WOA 时间和输出均消费 spec.layout。
缓存键仍包含 layout，不能跨布局复用同文件同变量的元数据。来源记录由声学准备增补实际观测标志。
环境模块不包含或链接公开声学类型、SDK、声场协议和求解实现。环境测试及 NetcdfFixture 工具使用原生环境选择；
依赖门禁同时检查直接/传递目标和实际编译头闭包，缺少必需编译证据时失败。

generic 声学准备消费直接声速、GEBCO 与显式底质；原格式会话另读取原声速、地形和三材料家族。
温盐到声速公式没有实现。输入/输出都是自有业务值，准备消费者通过 EnvironmentReader 读取本地环境文件。

## 公开与私有边界

`dcp_environment` 是独立静态目标，仅公开自身 `include/` 根，不传播 `src/modules` 或声学头。
`src/DatasetSpec.cpp` 维护无文件访问的规格规范化；`src/EnvironmentReader.cpp` 聚合读取会话、NetCDF RAII、
有界元数据缓存和文件身份复核；`src/sampling/SectionSampling.cpp` 维护纯数值采样。
NetCDF 和告警目标为 PRIVATE。调用方只链接 `dcp::environment` 并包含 `environment/Environment.h`，
无需借用私有头或通过旧 Contract/转发头接入。Reader 的公开析构在实现文件定义，跨接口只传自有 STL 值。

S5 只搬移和封装当前实现，规格、CF 缺测/缩放、缓存身份和 GlobalFast 数值表达式保持原有行为。
原格式读取由下面的工况会话独立建立，不用新政策覆盖 generic CF 的既有行为。
独立公开头消费者单独编译并链接 Reader、规格和采样入口；
既有环境与科学消费者验证读取和数值行为。

## 读取会话

EnvironmentReader 的私有 ReadSession 拥有一次打开的 NetCDF 文件、初始文件身份和共享只读元数据；读取后统一复核身份。仅 C API 调用与元数据缓存更新位于 NetCDF 同步边界内；文件身份检查、地理采样、数值转换和结果组装位于锁外。同次读取重复栅格列只读一次，复用已转换的输出列；缓存仍由各 EnvironmentReader 独立拥有。

GlobalFast 保留 span/count 分辨率和旧采样前缀；点数按请求距离与地理步长确定，保证实际与标注距离覆盖，不再用北向终点推算任意方位。有限方位先按 360 度规范化，再做三角运算；极区按实际覆盖拒绝，不产生无效索引。

## 原格式工况会话

`OpenSections` 的 Request 只描述实际文件选择、服务器 Data 资源根、完整方位、起点、查询距离、月份与频率，
不含声学角色、任务、协议或物理默认。声速格式显式选择 global `NC_DOUBLE sp_array(depth,lat,lon)` 或
regional `NC_FLOAT SVEL(DEPTH,LAT,LON)`；地形固定 `NC_SHORT elevation(lat,lon)`，材料固定二维
`NC_FLOAT SSS/ALPHA/SD(LAT,LON)`。原格式读取原始值，generic CF 的维序重排、属性缩放、默认fill和单位政策仍由原入口保持。

`SectionEnvironmentSession` 为独立 move-only RAII/pimpl 对象。它拥有实际文件句柄、共享只读元数据、冻结身份和
全部方向的小型采样计划；Reader 销毁或缓存淘汰不能使会话失活。所有原生和 generic NetCDF C API 访问共用同一个
串行边界，地理计算、原缺测处理与结果组装不占该锁。规划资源在元数据及采样数组分配前先按预算计费；
缓存命中的实际元数据仍由会话保活并计费，`PlanningSize()` 给出已预留的计费容量。没有整场矩阵缓存，
`ReadSection(directionIndex)` 只交付一个方向的自有数组，重复方位仍有独立槽位。

声速和地形各自使用原自动采样：纬度跨度/count、正北端点纬差的 `ceil+1` 点数、原 WGS84 实际距离调整。
`NativeSectionSampling` 同时保存完整位置、signed 原索引、Geo 实际距离轴及原物理标注轴，公开距离单位均为米。
Geo 内部原 km 运算在最后投影为米；物理标注严格保留 `resolution * 60 * 1.852 * pointIndex * 1000` 顺序。
材料使用原显式点数分支，借用地形已调整的 Geo 距离和点数，标签轴跟随地形；不能拿 labelRange 的末值当作 Geo 距离。
区域任一已确认方位/点越界时，整个工况重新使用原月份全球声速，并把区域已调整的 Geo 距离重新送入全球自动采样。
来源选择完成后才允许上层派发首个叶任务。

SSS 按 calendarMonth 选原月文件，ALPHA 按原 14 个频档最近值选文件（等距选低档），SD 使用原固定文件。
月份来自原文件选择，不使用 timeIndex 冒充；native timeIndex 必须为零。三材料返回原 float 值与实际地形标注轴，
不做衰减/密度换算。声速 FIO 首负或 NaN 截断，global 只按 NaN 截断，顶部缺测原填 1500；
`validSoundDepthCounts` 只表示原首缺测索引，不是新的物理条件。

原材料缓冲初始化 1600/0.80/1.80 后，实际 pointCount 内的负索引分支会明确写 NaN，真实存储 NaN 也保留。
原 MaxDisNum 未写尾部初值不会进入新的精确点数输出。S7 装配时的 NaN 1600/0.5/1.8、半空间、shear、无传播与角色
政策不在此层实施；读取失败、错布局或缺文件均明确失败，不用初始化默认掩盖。地形返回原正水深及大于 -10 高程归零，
接入旧 Elevation 物理接口时应使用明确 typed 适配一次取负，不能再 abs 或隐含换单位。

`Sources()` 只报告实际数组来源；`FrozenSources()` 另保留区域预检及已存在的潜在全球回退资源。
例如回退后的区域文件仍参与身份复核，却不会伪报为实际声速。`VerifySources()` 是唯一冻结身份入口，
读取前后、派发、消费和最终交付都复用它；同大小修改、同字节换 inode、删除或不可访问均返回 DatasetChanged。
当前实际构建/行为和原值等价性以统一阶段证据为准，接口和源码存在本身不是验收结论。
