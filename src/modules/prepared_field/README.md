# 已准备断面的结果合同

`dcp_prepared_field` 仅提供 STL 值及无状态 BTL1 编解码，不引用 JSON、protobuf、线程或传输实现。
一个结果表示一个水平方位的完整二维 TL 场，`TLout[iz * NRr + ir]` 的单位为 dB。

BTL1 v1 采用小端整数和 IEEE754 binary64，固定头为 32 字节：

| 偏移 | 字段 | 类型/值 |
|---|---|---|
| 0 | Magic | 4 字节 `BTL1` |
| 4 | Version | uint16，1 |
| 6 | HeaderSize | uint16，32 |
| 8 | NRz | uint32，接收深度数 |
| 12 | NRr | uint32，接收距离数 |
| 16 | NumThreads | uint32，本次实际求解线程数 |
| 20 | ScalarFormat | uint16，1（IEEE754 binary64） |
| 22 | Flags | uint16，0 |
| 24 | PayloadBytes | uint64，`NRz * NRr * 8` |
| 32 | TLout | 深度优先的连续 double64 |

维度和线程数必须为正；最多 4,000,000 个单元，完整正文最多 32 MiB。
调用方可进一步收紧字节额度。编解码拒绝未知头、非零保留位、长度不一致和非有限 TL，
不对合法 dB 数值作截断或重新平滑。Job 身份、执行回执及耗时由传输元数据与日志维护。
