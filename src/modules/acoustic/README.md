# acoustic — 声场业务

单断面任务/结果和 Codec 由 SDK 与插件共同消费。
Preparation/ 从 EnvironmentReader 输出构造声场环境和有效参数，处理原尾部规则、观测、网格与箱体。
Solver/ 接收已采样的内存环境，不依赖 HTTP、TaskClient、NetCDF 或 Global 部署目录。
Solver/Engine/ 是原计算核心的最小闭包，来源映射在 SourceManifest.json。

公开 SDK 的角色拆分/Job 协调/结果汇总在 src/sdk/acoustic；具体 Execute 在 Builtin/acoustic_tl。
数值基线与重放工具位于 test/acoustic/fixtures 和 reference，覆盖范围见各自 README。

## 实现与所有权

AcousticEnvironmentPreparer 在单次调用内保存采样字段，私有方法完成读取、修正、有效参数和装配。Codec 编解码共用领域校验，解码不重新编码 protobuf。Trace 模块的 RayTrace 拥有一条射线的推进与 influence 状态，只借用固定参数和线程声压缓冲。射线分配、线程合并顺序和数值精度保持原合同。
