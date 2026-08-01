# DCP 整改 V1.2 执行包

本执行包以当前仓库 Git commit 与 tree 为唯一代码基线，替代 V1.1 执行包。
执行不依赖外部归档；基线文件哈希直接从 Git blob 生成。

## 基线

```text
branch=2.1.1
head=0c750a0a8df9c8c832294c0e595e83dd1dfc5085
tree=ddc4a5a06521683ea6715e32ff89d2e35568d73d
tracked_files=448
Debug=构建通过；测试 55/56 通过
Release=构建通过；测试 55/56 通过
已知失败=dcp_scripts_package_install_test（缺少 F11 计划新增的 docs/release-notes-2.1.1.md）
```

以上结果为执行包修订时的实测值；F00 仍须在实际整改工作区重复验证并写入进度记录。

## 包内容

```text
综合问题：99
精确文件动作：464
整改阶段：13（F00–F12）
累计目录快照：13
阶段 Agent 指令：13
最终 tracked files：425
最终 src files：105
```

## 阅读顺序

1. `DCP整改方案_V1.2.md`
2. `DCP目标源码结构与模块职责_V1.2.md`
3. `DCP数据结构与接口合同_V1.2.md`
4. `DCP整改实施计划_V1.2.md`
5. `DCP综合问题清单_V1.2.csv`
6. `DCP文件变更白名单_V1.2.csv`
7. `AGENT_EXECUTION_RULES_V1.2.md`
8. 当前阶段的 `阶段目录快照/Fxx.txt`
9. 当前阶段的 `阶段执行指令/Fxx.md`
10. `DCP阶段验收矩阵_V1.2.csv`
11. `DCP基线清单_V1.2.txt`

## 执行规则

- 一次只执行一个阶段；
- 除 F00 外，上一阶段必须 `ACCEPTED`；
- 只允许修改当前阶段白名单；
- Scope 从 progress 中记录的阶段 `Start HEAD` 比较，覆盖阶段内已提交和未提交变化；
- 目录快照差异必须为零；
- 接口、Proto 字段号、状态机不可由 Agent 自行调整；
- 发现不可实现内容必须标记 `BLOCKED`；
- V1.1 执行包和旧 R/P 文档不得作为当前实现依据。

## 工具模板

`工具模板/` 中提供：

```text
check-remediation-scope.py
check-remediation-tree.py
progress.md
```

F00 将这些模板复制到仓库的固定路径。
