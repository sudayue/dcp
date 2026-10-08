# environment — 环境数据

DatasetLayout 和 SourceRecord 是环境模块内部类型；DatasetSelection 是 modules/environment/Contract 中的共享纯值选择，不含 layout。DatasetSpec 建立路径、布局、变量和时间选择的有效值；EnvironmentReader 隐藏 NetCDF 句柄、
维度/属性、局部读取、文件身份和有界元数据缓存。SectionSampling 负责纯数值地理采样。

四种显式布局为 GEBCO elevation、直接声速 sp_array、WOA t_an 和 s_an。
缺测/缩放按存储属性处理，使用动态层数而非静态数组；实际 WOA 102 层经过消费者验证。
NetCDF API 访问串行化，各对象拥有自己的缓存；替换文件触发失效。默认填充值覆盖全部允许的数值类型，在缩放前识别；坐标轴与业务变量维度必须一一对应。
声速观测和传播环境转换位于 src/modules/acoustic/Preparation，环境模块不承担声学角色选择。
MakeDatasetSpec(layout, selection) 显式建立规格；元数据、维度、单位、WOA 时间和输出均消费 spec.layout。
缓存键仍包含 layout，不能跨布局复用同文件同变量的元数据。来源记录由声学准备增补实际观测标志。
环境模块不包含或链接公开声学类型、SDK、声场协议和求解实现。环境测试及 NetcdfFixture 工具使用原生环境选择；
依赖门禁同时检查直接/传递目标和实际编译头闭包，缺少必需编译证据时失败。

TL 首期只消费直接声速 + GEBCO + 显式底质；温盐到声速公式没有实现。
输入/输出都是自有业务值，插件不读取环境文件。

## 读取会话

EnvironmentReader 的私有 ReadSession 拥有一次打开的 NetCDF 文件、初始文件身份和共享只读元数据；读取后统一复核身份。仅 C API 调用与元数据缓存更新位于 NetCDF 同步边界内；文件身份检查、地理采样、数值转换和结果组装位于锁外。同次读取重复栅格列只读一次，复用已转换的输出列；缓存仍由各 EnvironmentReader 独立拥有。

GlobalFast 保留 span/count 分辨率和旧采样前缀；点数按请求距离与地理步长确定，保证实际与标注距离覆盖，不再用北向终点推算任意方位。有限方位先按 360 度规范化，再做三角运算；极区按实际覆盖拒绝，不产生无效索引。
