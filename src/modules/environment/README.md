# environment — 环境数据

DatasetSpec 建立路径、布局、变量和时间选择的有效值；EnvironmentReader 隐藏 NetCDF 句柄、
维度/属性、局部读取、文件身份和有界元数据缓存。SectionSampling 负责纯数值地理采样。

四种显式布局为 GEBCO elevation、直接声速 sp_array、WOA t_an 和 s_an。
缺测/缩放按存储属性处理，使用动态层数而非静态数组；实际 WOA 102 层经过消费者验证。
NetCDF API 访问串行化，各对象拥有自己的缓存；替换文件触发失效。
声速观测和传播环境转换位于SDK 的 src/sdk/acoustic/Preparation，避免环境模块承担声学角色选择。

TL 首期只消费直接声速 + GEBCO + 显式底质；温盐到声速公式没有实现。
输入/输出都是自有业务值，插件不读取环境文件。

## 读取会话

EnvironmentReader 的私有 ReadSession 拥有一次打开的 NetCDF 文件、初始文件身份和共享只读元数据；读取后统一复核身份。会话始终位于现有 NetCDF 同步边界内，缓存仍由各 EnvironmentReader 独立拥有。
