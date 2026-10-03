# 原求解核心与准备数值夹具

18 个 TL JSON 保存原引擎输入、完整深度主序 TL、实际坐标、真实最小值和显示阈值。
首批七组为合成平底/等声速；扩展十一组含非恒定声速、吸收、插值、边界和波束。
BeamGeometricRay/BeamGaussianRay 使用原公共 setter 选择 g/b，避免把原 JSON 忽略值误当成有效基线。
原 1D PCHIP 重复性不足，不纳入数值通过结论；SDK 的二维环境走 Quad。

GlobalSamplingExpected.json 保存六组真实文件布局下的原采样轴/索引；ObservationExpected.json
保存原观测核 21 个有效值。来源和摘要分别保留，不把采样夹具当作整个旧服务已经运行。
ACT/MIX 汇总与正式链路在消费者中验证；原底质自动查询和 TaskClient 部署未执行。

可复现原对照工具在 [reference](../reference/README.md)；原生 native-f64 临时输出不是业务传输协议。

`task-v1.bin`（321 字节）和 `result-v1.bin`（327 字节）是 2026-10-03 内存求解重构前，
由旧 SectionCodec 的小型自有输入/结果生成的兼容样本，用于核对旧帧解码、原字段语义、
编码字节、来源、告警和 double 精度。
这些协议样本与原核数值夹具独立，数值期望没有重录。
