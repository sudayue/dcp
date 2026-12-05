# 插件宿主装配

公开进程入口为 <dcp/plugin/Process.h>。RunPluginMain 统一四种 CLI 模式、受管进程、描述失败输入和退出记录；
具体程序保留配置、包、身份与算法诊断规则。RunPluginProcess 接收本次命令并借用其受管上下文，
统一 RPC、信号、日志、启动回滚和退出保障。PluginLaunchOptions 交付实例选择、算法资源策略及附加描述输入。
ReadPluginLaunchOptions 读取公共 YAML 字段，PluginDataDirectory 返回实例数据根。
作者用 PreparePluginExecution 或 DescribePluginConfiguration 校验配置。
PluginProcessOptions、PluginHostApp、PluginHostGeneration、PluginShutdown 和 PluginInstanceSetup 属于宿主装配。
PluginIdentityResolver 通过默认目录只读核验静态身份。

ABI 宿主由 PluginPackage 读取包内清单和业务默认配置。实例 YAML 的 `plugin_config` 覆盖业务默认值，
旧顶层字段按清单声明转入，另有既有草案包的兼容映射。宿主将合并后的 JSON 交给插件 `create`，并追踪影响实例描述的包文件。
PluginAbiLibrary 校验表前缀及可选能力、加载发布描述。AbiPlugin 负责执行、缓冲交付、快照与工作流端口。
CLI 只依发布声明装配宿主策略。受管授权和启动控制台先于 `create`，实例文件日志在启动配置校验成功后打开。
发送排空等待 IOBuf 完成并归还外部缓冲。整代完成通信、执行与资源排空后由宿主收尾并卸载库。
