# DCP 代码实现整改记录

## 范围与验收
按用户批准的 P0—P7 顺序实施；保持 SDK、HTTP/RPC、Model ABI、配置与数据库 Schema。
C++17、LLVM 18 BlockIndent；对象拥有相关状态和不变量，纯计算保留函数；禁止按步骤过度拆类。
实施阶段未自动提交；现按用户后续授权分阶段提交，不部署或发布。数值 18 组逐值匹配；性能候选分别满足端到端门槛才保留。
最终要求 verify.sh full、独立原实现重放及针对性 ASan/UBSan 本次结果。

## 起点
- HEAD：0b06b69。工具、工作区状态与完整构建/测试输出保存在 build/verification/remediation/。
- 保留用户 AGENTS.md 修改、plugins/README.md 删除、data/ 与离线缓存；不清理无关文件。
- Debug/Release 正式构建和测试均 exit 0；详细跳过信息以 baseline-*-tests.log 为准。

## 阶段记录
- P0 已完成（Debug 回归 70/70）：抽取共享测试夹具；SDK 关键回归、声学准备和独立安装消费者使用小型数据。新增测试专用导出工具，不进入生产安装。
- P1 已完成：253 个手写文件中格式化 153 个；全仓格式通过、14 项工具合同通过；机械补丁 P1-format.patch 独立留存。
- P2 已完成：CalculationSession；SDK/端到端/独立消费者 4/4 通过（p2-sdk.log）。
- P3 已完成：Standalone 同代排空有 red/green 证据；Worker 共用清理；Job 接纳守卫与具体交付队列；Plugin 执行对象。生命周期 4/4、Job 5/5、Runtime/Model 5/5 通过。
- P4 已完成：环境读取会话、准备私有方法、Codec 共用校验、RayTrace。环境/Codec 3/3、求解/执行器 2/2、准备/SDK 5/5 通过，Release 正式构建通过。

## 剩余阶段
P5、P6、P7 由后续提交交付。各阶段提交以已验证的最终实现组织，完整验收记录在 P7 汇总。

## 旧 Bellhop 测试映射
旧测试依赖已不存在的 bellhop_core，无法构建且不属于当前产品接口。
- 物理输入、声源/网格/边界与波束参数：现有 TlSolverTest、SectionCodecTest、AcousticPreparationTest。
- 计算正确性：18 组冻结数值基线及独立 ReplayOriginal；正式调用：AcousticTlEndToEndTest。
- 原 JSON 文件读写、射线路径/到达输出、旧 setters：已退出产品范围，不恢复。
因此移除 test/algorithm/bellhop 旧源码、数据、注册和运行脚本，并从测试套件中移除空的 bellhop 分类。
