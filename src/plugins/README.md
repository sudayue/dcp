# plugins — 插件子系统

framework 提供作者接口、统一执行入口、登记会话与进程装配；acoustic 与 model 是正式独立进程。
源码不再按 Builtin/External 建立分类层，来源事实仍保留在 PluginDescriptor 中。

具体执行器依赖作者接口与领域实现，具体 Main 选择加载器并调用 PluginHostApp。
ModelPackage/ModelLibrary 维护 model_info.json+lib/ 及既有 string_ref/cstr ABI，通用框架不解析 Model 包。
Platform 与框架不互相链接实现，框架不链接声学/环境；当前不安装通用插件 SDK。
