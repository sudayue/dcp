# 外部副本边界修正

用户明确resources/fastaf只是外部copy，尽量不修改内部实现。本次全域整改不得因此把复制进入仓库的算法视为DCP自有实现。

- resources/fastaf本轮45个文件改动全部撤回，恢复本轮开始时的逐文件SHA；现对HEAD差异为0。
- 核心测试中的8个内核专属回归、辅助函数及两处API迁移一并撤回，FastAcousticTest.cpp恢复初始内容。
- SP14的维护来源前提撤销，verify.py及其测试恢复；外部copy不纳入默认DCP格式/静态分析扩域。
- 12项数学/内部资源/API建议转[外部上游候选](upstream-fastaf-candidates.md)；没有把恢复原实现说成已修复。
- 其余45项DCP自身整改保留：生命周期/完成权、节点与插件租约、通信、事务、部署工具及必要宿主/HTTP适配。

撤回前补丁和每文件原/后SHA保存在build/verification/design-remediation-2026-10-18/external-copy-boundary/withdrawn-external-kernel.patch及restoration.json，
不属于正式源码。恢复前逐文件证实初始基线等于HEAD，只撤回本轮改动，不覆盖用户既有修改。

原“58项全部完成”、当前内核新类型、全仓API最多5参及22,121符号最终覆盖结论已失效。
原final-coverage/final-symbol-map和数学台账作为撤回前历史快照保留；稳定声明/原测试也不能替代本次重新构建。
当前45项与上游/撤销状态见[结构化状态](remediation-status.json)。恢复后的Debug/Release各完整112/112、ASan/UBSan整体17/17均通过，
当前结果见[最终结果](remediation-results.md)及主计划。数值对照不再使用含已撤回修复的中间二进制证明当前版本等价。
