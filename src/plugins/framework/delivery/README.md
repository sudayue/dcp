# 插件任务交付

本目录由 `dcp_plugin_rpc` 提供任务交付、取消和状态查询协议，使用固定 Proto 命名空间。
PluginTaskDelivery 先保留运行资源并完整接收输入，再领取一次执行权；结果沿同一流发送，
有限结果确认恢复只查询原任务，不重发正文、不重执行算法。
同一确认线程按最早重试时间选择记录；慢失败重新退避，不按 taskId 抢占其他到期记录的确认机会。
建流失败可能同步通知关闭，接纳回滚与关闭通知共用同一次状态迁移。退役在账本锁内核对准确交付记录，
旧回调不能移除同一 taskId 的后续登记；执行权仍由 Runtime 独立去重。
PrepareTask 已核对并持有本次完整操作；Delivery 使用 Task::Contract 的冻结流投影，
不再通过操作名回查 Runtime 配置，也不把准备成功当作取得执行权。

结果确认线程、RPC 服务和 Server 由 application 的 PluginTaskEndpoint 统一拥有。
停止准入后仍保留确认通道至真实尾部；共享 TaskStream 的关闭与排空由整代协调。
协议适配仅使用公共合同，不包含或链接 Platform 内部协议。
