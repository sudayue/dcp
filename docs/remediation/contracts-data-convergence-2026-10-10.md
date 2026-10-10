# contracts / data 功能收敛实施记录

## 目标与边界

统一插件定义和广告，按插件、载荷、执行收敛公共合同；删除来源分类，adapter 仅保留在静态身份及加载侧。
RPC 升级 v7，静态身份及运维投影升级 schema 7；HTTP 保持 v3 路径并删除插件运维来源字段。
VERSION 保持 4.0.0，保留算法、调度、容量、超时和线程策略；不提交、部署或迁移用户正在使用的数据库。

## 基线

以本轮 WSL 工作区为准，已跟踪文件在开始时无改动；原有未跟踪 data/ 和离线依赖归档保留。
基线 HEAD、工作区状态及命令日志位于 build/verification/contracts-data-convergence/。
实际运行 `./scripts/run_tests.sh debug --suite contracts --suite data --suite transport -- --parallel 1`：
5/5 通过，包含当前 v6 Codec；本结果仅代表修改前基线。

## 阶段与验收

1. 合同功能收敛，统一共享定义、广告与 Codec 消费者；同步实际调用者与共同值测试。
2. 来源全链删除及 RPC v7/schema 7 切换，完成静态迁移、加载、发现、运维及交付脚本接线。
3. data 错误转换唯一化、标准时间类型替换和内部清理故障状态收敛；保留独立租约与释放时机。
4. 冻结现行文档后完成两配置全量、依赖、LLVM 18 质量和专项 ASan/UBSan/组件安装验证。

验收必须覆盖实际字段转换、授权/能力失败、消费权、到期/取消/Close 后借用存活和最后资源释放。
历史 v6 字段仅允许存在于历史迁移及对应夹具；旧运行组件不参与新链。

## 实现结果

contracts 只保留 PluginContract、PayloadContract、ExecutionContract 三个功能入口及共同格式规则。
PluginDefinition、组合 PluginCapabilities 的广告及实例广告由平台、宿主、Codec 直接共享。
共同定义、相等、启用和预算规则集中维护；无旧头转发、兼容别名或 PluginWire 字段快照。
来源分类及公共 adapter 全链删除，静态加载 adapter 保留；公共和平台内部 RPC 均为 v7。
静态 schema 7 的 6→7 迁移保留实际摘要、未绑定、停用、外部映射、外键及不可覆盖触发器。
运维 schema 7 使用新受管路径，旧显式路径仍诊断降级并保留原文件。

data 保留独立文件、发布、读取和通信职责。ToDataFailure 在存储目标维护唯一错误映射；
DataTimePoint 和通信层 StorageFailure 删除，客户端公共头不依赖生产者存储。
内部清理故障由饱和失败计数维护，快照计算 cleanup_failed；三种租约及物理释放时机保持。

## 实际验证与证据

所有日志均位于 build/verification/contracts-data-convergence/，使用本轮重新配置的实际测试目录。

| 实际命令/范围 | 结果与日志 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 正式程序通过；debug-production.log、release-production.log |
| 阶段一 Debug 合同、数据、Codec、登记和目录选择 | 13/13；phase1-tests.log |
| `./scripts/run_tests.sh debug -- --parallel 1` | 全量覆盖107项，105项通过；debug-final.log |
| Debug 两个旧版本夹具修正后按精确目标复验 | 2/2；debug-fixtures-final.log；最终107项均有通过证据，未把失败批次记为全量通过 |
| `./scripts/run_tests.sh release -- --parallel 1` | 全量107/107；release-final.log |
| 两模式实际依赖门禁 | 通过；dependencies-debug-final.log、dependencies-release-final.log |
| 静态 Schema、登记和迁移脚本回归 | 21用例通过；schema-tests3.log；全量 CTest 再次覆盖 |
| 运维投影只读脚本回归 | 5用例通过；status-final.log；全量 CTest 再次覆盖 |
| LLVM18任务手写文件格式 | 143文件通过；format-files.txt、format-final.log |
| Debug关键生产与消费者tidy | 22不同编译单元覆盖；quality-tidy.log及tidy-repair.log、tidy-codec-final.log修正复验，无最终阻断 |
| 既有ASan/UBSan与LSan专项 | 最终15/15；asan-final-build.log、asan-final-tests.log |
| 文档冻结后的两配置组件包复验 | Debug/Release各1/1；package-debug-final.log、package-release-final.log |

首轮问题和原失败日志完整保留：操作表预算绑定位置曾被错误移动，导致投影回滚和发现超时；已恢复
操作表原13列绑定并验证独立预算、完整事务和正式三拓扑。部分静态SQL/协议夹具仍用旧列和版本，
修正后定向及Release全量通过。测试optional守卫补齐分析器可见分支，没有增加抑制。
职责清单比较曾因源列表顺序失败，已同步严格清单；没有放宽依赖门禁。

完整矩阵包含三种Platform拓扑、Compute/Workflow、Model两种ABI、DataRef、取消、嵌套、停止重启、
最终下载、组件安装及安装后正式进程链。LSan只沿用既有BrpcLeak.supp，错误即停和泄漏检测保持。
未执行TSan、性能矩阵或aarch64实机；未迁移用户正在使用的库，未提交、部署或发布。
实施与验收完成。最后仅补记本记录中的实际验证结果，没有更改打包共享的现行架构、参考或验证文档输入。
