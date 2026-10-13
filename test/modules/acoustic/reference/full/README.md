# 完整原声学参考驱动

本目录只在独立构建目录编译原快照；不链接 DCP 声学、HTTP 或宿主实现，不改 Global、生产依赖或冻结的 18 组科学/v1 字节夹具。

正式参考采用一致的 `Global/1` 快照：`ScjsExeNew` 原 22 参数入口、`JsonPro`、`Cal/Geo/CalDepthNum`、原 `NcCommon` 六份实现、26 份 NetCDF C++4 wrapper、本地 `CalTLFast/FastAcoustic` 数值闭包和 `ScjsResIO`。54 个编译源逐项列出，原源码/头摘要和所有适配保存在 `SourceManifest.json`；编译实际借用的 Eigen/json 等头摘要在 `DriverManifest.json`。Global 根当前没有可用 Git HEAD 时，保留退出码和诊断，用完整文件摘要建立身份。

适配只包含：本地 JSON 代替 TaskClient 任务获取，进度上传旁路留证，数据/结果/临时配置根重定位，限制执行线程预算，以及旁路记录解析、原查询、各角色场和每次实际物理 JSON。原默认值、单位、读取与缺测分支、表达式、累积、RX/TX 顺序、平均、深度裁剪、显示统计和文件正文保留。Boost 1.90 的未使用旧 timer 头移除、隔离 JSON include 修正和已有 Boost::process 链接仅用于编译适配，均不提供数值替身。GC sections 剔除未调用的外部 HTTP 连接分支；参考调用本地 FastAcoustic。

```bash
python3 test/modules/acoustic/reference/full/RunReference.py build \
  --output build/verification/unified-1012/s4-original-full-v2 \
  --global-dir /home/ss/workspace/Global --netcdf-root <现有NetCDF-C包目录>
python3 test/modules/acoustic/reference/full/RunReference.py run \
  --output build/verification/unified-1012/s4-original-full-v2 \
  --data-root build/verification/unified-1012/s4-reference/data \
  --run-root build/verification/unified-1012/s4-original-run \
  --case test/modules/acoustic/reference/full/ActiveCase.json \
  --task-id active-bin-final --format bin --threads 1
python3 test/modules/acoustic/reference/full/test_tool_guards.py
```

构建最多并行 2。输出目录初次必须不存在；`--refresh` 只重生成本工具的副本，保留旧摘要和每次失败日志。原资源相对名保留；完整计算用数据根为 cwd 和短 `sp_1.nc` 参数，避免改变原按路径长度区分来源的规则。每次运行先后复核全部数据文件的设备/inode/长度/mtime/ctime/SHA 以及源码身份，记录真实命令、退出码和耗时。已有任务结果目录拒绝覆盖。

`trace.jsonl` 保留解析值、查询的实际来源/点数/距离/轴/索引、NC 原值及原缺测处理后的矩阵、单/RX/TX 原场。`physicalInput` 事件记录每次求解前的完整原 JSON；旧入口双角色使用相同临时文件名，旁路事件分别保留 RX 和 TX 输入，不修改原命名。`report.json` 汇集任务参数、21 个位置参数、输入身份、完整物理输入和输出文件摘要。这里的成功要求非空实际场和原文件；完整文件可消费的门槛另由 `reference/files/ConsumeDriverFiles.py` 原读取器逐值验证。

`original_reader_probe` 输入一个 JSON（`file/type/source/longitude/latitude/directionsDeg/distanceKm`，可选 `pointCount`），调用原 `AcModelQuery`。设置 `DCP_ORIGINAL_DATA_ROOT` 和 `DCP_ORIGINAL_TRACE`，输出全部轴、索引、原/处理后值，以及原 Geo 方法生成的位置；不使用 Python 距离近似作为原读取证据。

当前验收覆盖 ModelCode 14 的四方位梯度环境，单角色和 ACT 双角色、BIN/TXT。旧双角色各自读取环境两次；后续生产共享一次环境须证明输入逐值相同。当前 flat 新入口新增的 rough surface 默认 true/rms 0.5m、单角色观测、19/20 本地模型及缺测口径变更没有并入本参考；这些是不同源版本的合同差异。当前 flat 模型缺失配套新增实体成员，不能补造默认后宣称与旧 oracle 相同。旧 1D PCHIP 已知未定义行为、其他模型和真实生产数据完整计算不在本次四工况通过范围，原冻结夹具保持不变。
