# utils — 工具模块

提供项目通用的工具头文件。

> 注：工具头按职责逐步拆分到独立子目录（如 `log/`、`uuid/`），本目录仅保留尚未迁出的零散工具。

## 关键文件

| 文件 | 职责 |
|------|------|
| `HttpJsonHelper.h` | HTTP JSON 响应统一后处理（解转义 brpc json2pb 自动转义的 proto string 字段） |

## 已迁出

| 原文件 | 新位置 |
|--------|--------|
| `log.h` | `log/Log.h`（日志宏 + `dcp::log::Init`） |
| `uuid.h` | `uuid/Uuid.h` |
