# S7 原参考分支与物理消费者

本目录只维护独立验收场景和工具。等价性来源是用户确认的完整 `Global/1` 快照，以及 S4 冻结原驱动的源文件、编译和文件消费证据。现行 DCP 消费者的通过记录单独保存，原参考通过不能代替新消费者通过。

- `Expected.json` 保存 49 个完整原驱动场景的选择身份，其中 45 个为有定义成功。频率拒绝 1 个、Ray/Arrivals/EigenRay 的原未定义 TL 路径 3 个单列；不得把原 SIGSEGV 当作新实现必须复现的行为。
- `S4Expected.json` 保存原四份 single/ACT × BIN/TXT 记录，共 24 个完整物理输入及真实旧文件读取结果。原 24 组夹具和 S4 报告保持原值。
- `DirectNoneExpected.json` 保存六种单位的真实无附加吸收原执行。完整 task 的 `attn=None` 会保留原结构默认 Thorp，不能替代显式 `SSP.Thorp=false`、`SSP.Franc_Garr=false` 的直接原核对照。
- `MonthExpected.json` 保存参数月份 12、原声速来源月份 1 的全球、区域保留和区域回退三个完整原驱动分支。材料月份跟随原实际来源，固定 SD 资源不随月改变。

`PrepareScenarios.py` 从原同格式梯度生成器建立隔离数据变体；`RunScenarios.py` 调用冻结完整原驱动和原文件消费工具；`FreezeScenarios.py` 只允许新建预期，拒绝覆盖原值。RX/TX 混合无传播时，原 trace 的共享深度轴会丢失 RX 尾部，本目录明确登记同物理输入独立原执行的补充证据，不补造未观察数值。

`RunComparison.py` 每次生成独立同格式数据，用真实插件消费者完成计划、任务、配置、准备、v1 编码解码、求解和平均裁剪。它不要求 Global 或 ignored 原执行目录可用。`VerifyScenarios.py` 将 wire 直接与原 fixed6 JSON 比较，求解期 effective 参数仅按原 `get<float>`、float Box/步长和自动步长规则构造预期；媒体、网格、派生阵元位置不再舍入。

```bash
python3 test/modules/acoustic/reference/scenarios/RunComparison.py \
  --executable build/debug/test/plugins/acoustic/dcp_acoustic_physical_input_consumer \
  --expected test/modules/acoustic/reference/scenarios/S4Expected.json \
  --output build/verification/unified-1012/s7-reference-current-s4 --solve --threads 1
python3 test/modules/acoustic/reference/scenarios/RunDirectComparison.py \
  --executable build/debug/test/modules/acoustic/native/dcp_acoustic_direct_physics_consumer \
  --output build/verification/unified-1012/s7-reference-current-none
python3 test/modules/acoustic/reference/scenarios/TestScenarioTools.py \
  --report build/verification/unified-1012/s7-reference-toolguards-current.json
```

验收比较完整角色及交付轴、索引、方位、输入和矩阵形状。正常 TL 最大绝对误差不超过 0.01 dB，原约定的 120/160 填充值及显示统计精确比较。原内部 median/std 保留在参考记录中；当前公开消费者只陈述其实际提供的 minimum/displayThreshold，不伪造内部统计输出。

工具回归使用有来源 SHA 的真实 CLI 输出快照，覆盖空/未知/重复选择、错误角色与关联、缺失或错误形状、单位和模型、非有限值/错误布尔类型、wire/effective 精度混淆、轴变化、超限 TL 及填充值变化。`OriginalBranchProbe.cpp` 是隔离原库探针，不属于生产目标。所有实际命令、非空选择、首次失败和复验保存在 `build/verification/unified-1012/s7-reference-*`；本 README 不宣称 S7 全部阶段门槛已完成。
