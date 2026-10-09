# 声学业务协议

acoustic_section_v1.proto 定义断面输入和物理结果，acoustic_calculation_v1.proto 定义完整合成结果。
协议属于声学领域，使用全仓共用的 Proto 生成规则，继续形成独立 dcp_protocol_acoustic_v1 目标。
通用执行链只转发带 schema 的字节或 DataReference，不链接或解释这些声学消息。

字段编号、package、版本、生成头和安装位置保持不变；手写 codec 位于相邻 codec 目录。
