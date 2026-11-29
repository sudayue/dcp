# 插件宿主装配

公开进程入口为 PluginProcessMain.h：RunPluginMain 统一四种 CLI 模式、受管进程、描述失败输入和退出记录；
具体程序保留配置、包、身份与算法诊断规则。RunPluginProcess 接收本次命令并借用其受管上下文，
统一 RPC、信号、日志、启动回滚和退出保障。PluginProcessOptions 不含 ManagedProcess。
作者用 PreparePluginExecution 或 DescribePluginConfiguration 校验配置，不接触运行代次的配置类型。
PluginHostApp、PluginHostGeneration、PluginShutdown、PluginInstanceSetup 仅供框架内部装配，不安装。
