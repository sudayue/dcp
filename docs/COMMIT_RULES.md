# DCP 提交规范

## 1. 提交信息格式

```
<类型>(<范围>): <简短描述>

[可选的详细说明]
```

范围（scope）可选，如 `master`、`worker`、`common`、`plugin` 等。

## 2. 类型前缀

| 前缀 | 说明 |
|------|------|
| feat | 新功能 |
| fix | 缺陷修复 |
| refactor | 代码重构（不改变功能） |
| docs | 文档更新 |
| style | 代码格式调整（不影响功能） |
| test | 测试相关 |
| chore | 构建/工具/辅助任务 |
| perf | 性能优化 |
| ci | CI/CD 相关 |

## 3. 规则

1. **语言**：提交信息使用中文描述
2. **简短描述**：不超过 50 个字符
3. **详细说明**：超过一行时，与简短描述之间留空行
4. **类型小写**：类型前缀统一使用小写
5. **冒号后空格**：类型与描述之间有空格
6. **禁止 AI 工具署名**：提交信息中不得包含 AI 工具（如 Qoder、Cursor 等）的署名或推广链接

## 4. 示例

```
feat(docker): 添加 Docker 容器化部署支持

- 添加 Dockerfile 和 docker-compose.yml
- 添加容器启动/停止脚本
- 支持 Master 和 Worker 分离部署
```

```
fix(worker): 修复 worker 启动时 master 未就绪的问题

添加启动脚本中的 master 就绪等待逻辑
```

```
refactor(scripts): 重构 package.sh 使用函数封装

- 提取 copy_binaries、copy_configs 等函数
- 从 heredoc 内联生成改为读取源文件
```
