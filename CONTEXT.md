# DCP 领域语言

DCP 将不同来源的算法封装为独立插件进程，并通过统一身份完成注册、发现与任务路由。

## Language

**插件标识（Plugin ID）**：
所有插件共有的稳定身份，也是执行链路最终使用的路由标识。
_Avoid_: 模型 ID、Catalog ID

**Host 插件（Host Plugin）**：
由插件清单描述并通过通用插件宿主运行的插件，不具有 Model ID 或模型描述。
_Avoid_: 模型插件、ZIP 插件

**模型插件（Model Plugin）**：
由 ModelManager 运行的外部模型包，具有模型描述，并可通过 Model ID 发起任务。
_Avoid_: Host 插件、普通插件

**模型描述（Model Description）**：
模型插件随包提供的自描述信息，独立于 Catalog。
_Avoid_: Catalog 条目、插件清单

**Catalog（PROPOGATION.json）**：
`config/PROPOGATION.json` 中外部提供的模型集合，为匹配的模型分配 Model ID；它不是模型描述的来源。
_Avoid_: ModelIndex、模型描述

**模型标识（Model ID）**：
Catalog 为模型插件提供的任务路由别名，仅在解析后转换为 Plugin ID。
_Avoid_: Plugin ID、Catalog 文件标识

**ModelIndex**：
当前有效模型插件的只读运行时索引，关联 Model ID、Plugin ID 与模型描述；Host 插件不属于该索引。
_Avoid_: 模型目录、Catalog、模型库存、ModelManager 控制面
