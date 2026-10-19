# plugins — 插件子系统

framework 提供作者接口、统一执行入口、登记会话与进程装配；FastAcoustic 与 model 是正式独立插件实现，
分别生成 dcp_plugin_acoustic 与 dcp_plugin_model 进程。
源码按具体插件业务和加载器组织；公共合同不维护 Builtin/External 来源分类。

具体执行器依赖作者接口与领域实现，具体 Main 选择加载器并调用 PluginHostApp。
ModelPackage/ModelLibrary 维护 model_info.json+lib/ 及既有 string_ref/cstr ABI，通用框架不解析 Model 包。
Platform 与框架不互相链接实现，框架不链接声学/环境；当前不安装通用插件 SDK。
