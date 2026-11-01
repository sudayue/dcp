# 运维投影

`NodeProjection` 读取节点权威快照，单向对账到 `RuntimeDb`；投影失败不影响任务调度、节点登记或业务状态。

`NodeProjection` 直接拥有变化标记、同步状态和后台线程，借用 `RuntimeDb`；数据库及快照读取器借用的资源
须覆盖投影对象寿命。调用方串行执行 `Start`/`Stop`，析构时停止并等待后台线程退出；快照读取器不得调用
`Stop`。同一时刻只维护一个在途完整快照，期间的变化合并为下一轮读取；失败保留待处理标记并退避重试，
`Wait` 只有在无待处理变化、无在途快照时返回成功。

投影采用格式 14，默认路径为 `data/platform_runtime_v14.db`。完整操作仅保存于 operation_runtime，包含输入/输出编码、启用状态和实际 IO，不再区分操作种类。
禁用操作保留发布合同，其实际 IO 为 NULL；不保存重复的 operations/enabled_operations JSON。
plugin_runtime 的 published 五项容量来自发布上限，effective active/live sessions 来自实际实例；
RPC 未报告的实际队列容量为 NULL，不能用发布上限代替。

`Initialize` 先持有路径排他锁，再检查已有数据库的 `PRAGMA user_version` 与
`runtime_meta.projection_kind`。只有格式 7/8/9/10/11/12/13/14 与各自 dcp.platform.runtime.vN 标记逐字节一致的受管投影允许重建为格式 14；
未知版本、缺失标记和版本标记混用均保留原文件。发布只投影 plugin_id 与 version，不保存内容摘要。
锁持有至 `Close`，初始化失败仍保留已取得的锁。每次重建将就绪状态置为 0，由装配方明确设置就绪。

完整快照在同一 SQLite 事务中更新。缺失节点保留离线历史，插件与操作能力只保留在线快照。
同批插件及同实例操作的 INSERT 分别只编译一次，通过 `sqlite3_reset` 复用语句；
每行完整重绑所有参数，包括禁用操作和未知进程身份的 NULL，不缓存跨事务语句。
语句由 unique_ptr 直接调用 sqlite3_finalize 释放；SQL 错误在连接锁内读取 sqlite3_errmsg，不另行分配错误正文。
瞬态写锁争用可重试，事务失败保留此前完整快照；新外部工具以只读事务查询格式 10/11/12/13/14 与匹配的受管标记。
事务守卫覆盖所有未提交退出，包括内存分配抛出的 C++ 异常；回滚在连接锁内完成，
异常交由投影循环隔离后重试，后续有效快照可以继续提交。

三种角色由 PlatformGeneration 拥有同一个 RuntimeDb 和 NodeProjection。control 写 cluster，execution 写 local，
combined 同时写两者；local 直接从 PluginDirectory 取得，cluster 从 NodeDirectory 接受的节点报告取得。
所有表的范围均进入主键及外键，同一个插件 UUID 在 combined 的两个范围内可各出现一次。
同一事务提交 runtime_meta、worker_runtime、plugin_runtime、operation_runtime，缺失节点保留离线历史。

runtime_meta 保存 owner_pid、owner_start_ticks、owner_instance_id、role、node_endpoint、ready、snapshot_sequence、
committed_at_ms（UTC 毫秒）与 committed_monotonic_ms（本机 CLOCK_MONOTONIC 毫秒）。初始化 ready=0；
全部角色启动阶段完成后请求 ready=1，仅随完整快照事务发布。每秒重新采样并推进序号和时间；内容未变时仅提交元数据，变化时才完整对账；
停止先撤销 ready，再停止并等待投影线程归还目录借用。写入失败不会阻止业务排空。

watchdog 通过原生 --describe_config 的 projection_path 定位本机数据库，启动确认只接受格式 14 和匹配标记。
每 100ms 采样，共享并发读事务；最新提交的单调年龄须在 0 至 5 秒，元数据须匹配本次 PID/start_ticks、角色、端点和 ready=1。
插件另外须在 local 范围匹配本次 process_id/process_start_ticks、所属 Platform UUID、端点和实例名。缺失、忙碌或旧数据在期限内重试；
单阶段 60 秒、首次总期限 120 秒，到期启动失败并回收本次持有的进程。启动完成后不再用投影触发重启。

dcpctl status 在线与离线均展示只读投影，显式路径优先，否则使用原生配置描述；没有描述时优先 v14，
缺失可只读回退 v13/v12/v11/v10，并标为 historical。历史格式、陈旧快照和进程存活分别展示，不作为启动确认。
v10 的 max_running 仍解释为发布上限，实际 active 未知。读取版本、元数据、节点、插件和操作使用同一只读事务。
静态身份库 plugin.db 保持 Schema 12；HTTP v4、RPC 不随运行投影版本变化。

插件进程字段随登记及节点完整报告原样传递，UUID 仍为业务实例身份。process_id 与 process_start_ticks
是本机运维元数据，未知旧请求以 0/0 接纳并投影为 NULL/NULL，不用于就绪确认或路由。
watchdog 与服务处于同一本机 PID 命名空间；start_ticks 保留 Linux 原始 tick 单位，与 Python /proc 读取一致。

NodeProjection 保留最近一次成功快照作为比较基线，共享广告已有的预算所有权；不复制完整广告正文。
比较覆盖身份、在线状态、序号及实际实例广告，不依赖本机固定的 sequence 或 shared_ptr 地址。
采样、比较或写入失败即释放基线，下次强制完整对账。RefreshSnapshot 只接受仍可用且已提交过完整
快照的数据库，重建后的 sequence=0 必须重新对账；采样失败不更新保鲜时间。

SQLite 连接由独占 RAII 句柄持有，打开失败返回的非空句柄同样先接管；语句/事务先退出，
连接随后关闭，目录 owner 最后释放。关闭错误处理政策保持既有行为，不引入额外连接管理层。
