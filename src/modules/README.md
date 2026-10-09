# modules — 可复用领域实现

environment 维护环境文件、显式布局和局部读取；acoustic 维护物理合同、计算计划、准备、合成及独立数值求解。
acoustic/codec 维护 JSON 与声学 protobuf v1 的业务编解码；Proto 定义仍在全仓统一入口生成。
领域模块没有进程 Main，不管理 Job/TaskTree，不依赖 Platform 或插件框架。

contract、preparation、solver、codec 分别编译。具体声学插件组合这些能力，平台只转发拥有的业务字节。
数值公式、浮点累积顺序、来源与独立原核参考保持既有合同；验证见 docs/verification.md。
