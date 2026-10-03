# acoustic — 声场业务

单断面任务/结果和 Codec 由 SDK 与插件共同消费。
Preparation/ 从 EnvironmentReader 输出构造声场环境和有效参数，处理原尾部规则、观测、网格与箱体。
Solver/ 接收已采样的内存环境，不依赖 HTTP、TaskClient、NetCDF 或 Global 部署目录。
Solver/Engine/ 是原计算核心的最小闭包，来源映射在 SourceManifest.json。

公开 SDK 的角色拆分/Job 协调/结果汇总在 src/sdk/acoustic；具体 Execute 在 Builtin/acoustic_tl。
数值基线与重放工具位于 test/acoustic/fixtures 和 reference，覆盖范围见各自 README。
