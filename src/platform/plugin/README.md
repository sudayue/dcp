# 通用插件运行框架

本目录提供内部 PluginExecutor、PluginRuntime、注册/RPC、身份解析与 PluginHostApp。
具体进程为 src/plugins/Builtin/acoustic_tl 和 src/plugins/External/Model。

~~~text
PluginExecutor.h       同步 Execute 与 PluginExecutionContext
Runtime/               有界队列、真实执行槽、完成权、注册维护与停止
Rpc/                   v3 Probe/Execute 与注册客户端；协议转换和请求所有权
Identity/              schema 6 静态发布只读解析
App/                   已加载实现的生命周期组合、实例配置和失败回滚
~~~

Execute 借用本次输入和上下文，返回拥有载荷的 ExecutionOutcome，不保留参数引用。
Descriptor 由装配层确定；实例 UUID 每次启动重新生成。
Runtime 同时限制运行/排队条数和输入字节，回调在锁外且只交付一次。
超时只结束等待，算法与已接管完成权的回调尾部都退出后才释放真实槽、请求和动态库。期限/停止通知由两个可回收通知线程处理，Monitor 不调用外部回调；通知积压仍占运行/排队名额及排队输入字节。两个通知线程都阻塞时通知可排队，Monitor 仍推进期限与故障停止；WaitStopped 按配置期限返回排空结果，不在阻塞回调中等待自身。

PluginHostApp 在当前具体进程中启动监听/Runtime/登记，不拉起其他进程。
外部动态库 ABI 封装在 External/Model，不进入通用框架；当前没有可安装的通用 Plugin SDK。
