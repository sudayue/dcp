# 插件宿主装配

公开进程入口为 <dcp/plugin/Process.h>。RunPluginMain 统一四种 CLI 模式、受管进程、描述失败输入和退出记录；
具体程序保留配置、包、身份与算法诊断规则。RunPluginProcess 接收本次命令并借用其受管上下文，
统一 RPC、信号、日志、启动回滚和退出保障。PluginLaunchOptions 交付实例选择、算法资源策略及附加描述输入。
ReadPluginLaunchOptions 读取公共 YAML 字段，PluginDataDirectory 返回实例数据根。
作者用 PreparePluginExecution 或 DescribePluginConfiguration 校验配置。
PluginProcessOptions、PluginHostApp、PluginHostGeneration、PluginShutdown 和 PluginInstanceSetup 属于宿主装配。
PluginIdentityResolver 通过默认目录只读核验静态身份。
