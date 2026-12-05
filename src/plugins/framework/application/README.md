# 插件宿主装配

RunPluginMain 统一 CLI、受管进程、描述输入追踪和退出记录。PluginPackage 读取清单、业务默认配置，
将实例 YAML 的 plugin_config 覆盖交给插件 create。宿主统一核验发布策略和静态身份。
inspect 读取包默认发布，describe_config 提供实际实例发布与部署配置。serve 要求非空实例名和有效监听端点。
数据目录按 data/plugins/<组件>/<实例名> 布局。

AbiPlugin 由运行时持有，直接从执行状态构造 C ABI 调用。子调用复用 ChildCallSession 的执行槽让出、窗口、
限额、取消和回执机制。受管授权与启动控制台先于 create，实例日志在启动参数校验成功后开启。
发送排空等待 IOBuf 完成并归还外部缓冲。整代完成通信、执行与资源排空后由宿主收尾并卸载库。
