# modules — 可复用领域实现

`environment` 提供独立环境文件读取、显式数据布局和地理采样。
`prepared_field` 提供完整二维 TL 结果值与 BTL1 编解码，只依赖 STL。
这两个模块没有进程 Main，不管理 Job/TaskTree，不依赖 Platform 或插件框架。

Bellhop 原核由 `cmake/DcpFastAfModel.cmake` 根据固定快照和补丁构建，具体声学插件负责装配与执行。
环境和业务参数由调用端准备，Platform 传输完整输入和结果。协议见
[prepared_field/README.md](prepared_field/README.md)，实施与验证见
[prepared-field-implementation.md](../../docs/prepared-field-implementation.md)。
