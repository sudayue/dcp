# modules — 可复用业务实现

environment 与 acoustic 同级。它们没有自己的服务 Main，不拥有 DCP Job 编排。
调用方 SDK 复用环境读取/声学准备，声场插件复用求解器。

| CMake 目标 | 消费者与边界 |
|---|---|
| dcp_environment | EnvironmentReader，显式 NetCDF 布局/局部读取，业务值输出 |
| dcp_acoustic_contract | SectionTask/SectionResult 与业务编码，SDK/插件共享内部合同 |
| dcp_acoustic_preparation | 环境到声学断面的转换，SDK/测试使用 |
| dcp_acoustic_solver | 内存求解，具体声场插件/数值测试使用 |

共同合同避免双方把同一矩阵顺序、单位、实际轴和版本实现两遍；它是业务消息边界，不是公开 SDK。
平台通用执行链只转发拥有的业务字节，不解析声场合同。
首期安装只导出 dcp::acoustic SDK；内部构建目标不等同于独立公共 SDK 包。
