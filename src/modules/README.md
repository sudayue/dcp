# modules — 可复用业务实现

environment 与 acoustic 同级。它们没有自己的服务 Main，不拥有 DCP Job 编排。
调用方 SDK 复用环境读取/声学准备，声场插件复用求解器。

| CMake 目标 | 消费者与边界 |
|---|---|
| dcp_environment | EnvironmentReader，显式 NetCDF 布局/局部读取，业务值输出 |
| dcp_acoustic_contract | 纯输入合同、业务计划、物理结果合同与合成；仅标准库及共享值头 |
| dcp_acoustic_preparation | 环境到声学断面的转换，SDK/测试使用 |
| dcp_acoustic_solver | 内存求解，具体声场插件/数值测试使用 |

声学纯合同维护单位、实际轴、角色与合成；消息身份和编解码独立位于 common/Protocol/Acoustic。共享目录不构成聚合全部业务目标的库。
平台通用执行链只转发拥有的业务字节，不解析声场合同。
首期安装只导出 dcp::acoustic SDK；内部构建目标不等同于独立公共 SDK 包。
