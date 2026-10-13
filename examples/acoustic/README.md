# 完整声学请求示例

`Request.json` 是 `POST /api/dcp/v4/plugins/acoustic/calculate` 的唯一 `{plan, task}` 请求形状。
它保留示例位置150°E/30°N、500 Hz、100米单源、5公里范围、0.5公里距离分辨率、200米深度分辨率、31条射线以及90/0/90的有序方向。
`calRange`、`rangeResolution` 的单位是公里；深度、`depthResolution`、`deltas` 是米，频率是Hz，方向和开角是度。
成功下载的是 `AcousticPayload.version=2` 的完整 `CalculationResult`，包含工况、方向、声场与实际执行回执。

源路径只选择服务器已经登记的身份，不能通过请求任意读取文件。
本例 `sp_1.nc` 和 `GEBCO_2026.nc` 对应现行配置示例中的两个文件名；生产 plan 需要它们分别以原格式
`GlobalSoundSpeed`（`sp_array`）和 `GebcoElevation`（`NC_SHORT elevation`）登记。
声速登记同时提供 `resource_root` 与 `calendar_month: 1`；三材料必须在该资源根下具备：

- `SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc`，变量 `SSS`。
- `SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq500.nc`，变量 `ALPHA`。
- `SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc`，变量 `SD`。

`sedimentFilePath` 保留原入口量，实际材料来源由已登记声速家族与资源月确定。
原资源月份从 `sp_1.nc` 来源身份解析；`plan.calMonth` 不改选材料。
可用配置的 `source_path` 登记原选择身份，或使用没有歧义的已登记文件名。

当前 `config/plugins/acoustic/example.yaml` 保留用户已有 `DirectSoundSpeed`/`GEBCO` 的 generic CF 布局和路径。
这组配置继续用于 generic 能力，不能直接运行本例的原 plan 生产入口；部署前需具备上述原格式家族及明确登记。
不要仅改变 layout 文本来冒充原资源，也不要覆盖现有用户数据。
原格式地理覆盖必须包含示例位置与各方向；真实 HTTP 系统回归使用工具生成的120.5°E/20.5°N测试家族。
