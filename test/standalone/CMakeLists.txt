# Standalone 模块测试构建配置
#
# 注：原 Standalone 集成/端到端/系统测试依赖已废弃的 LocalJobExecutor +
# AlgorithmRegistry 静态注册架构（StandaloneApp 已切换为 WorkerComponent +
# RegisterModel RPC 模型 B），随该机制一并移除。如需恢复单机端到端测试，
# 应基于真实 bellhop 插件进程 + RegisterModel RPC 路径重新编写。
