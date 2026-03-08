# BellhopLY 技术文档

本目录包含 BellhopLY 射线追踪程序的技术文档，帮助开发者理解算法原理、掌握 API 使用方法并正确集成到项目中。

## 文档索引

| 文档 | 说明 |
|------|------|
| [algorithm-principle.md](algorithm-principle.md) | 算法原理 - 射线追踪理论基础、BELLHOP 算法流程、波束类型与运行模式 |
| [api-reference.md](api-reference.md) | API 参考 - bhc_interface 类完整方法说明、数据结构定义 |
| [configuration.md](configuration.md) | 参数配置 - 声速剖面、边界条件、波束参数、接收位置等配置说明 |
| [json-format.md](json-format.md) | JSON 格式 - 输入输出 JSON 格式定义、字段说明 |
| [file-format.md](file-format.md) | 文件格式 - ENV 输入格式、输出文件格式详细说明 |
| [dcp-integration.md](dcp-integration.md) | DCP 集成 - 与 dcp 分布式计算框架的集成指南 |
| [examples.md](examples.md) | 使用示例 - 射线追踪、传播损失、到达结构等示例代码 |
| [performance.md](performance.md) | 性能调优 - 计算量估算、线程配置、常见问题 |

## 快速开始

### 基本使用流程

```cpp
#include "bhc_interface.h"

int main() {
    // 1. 创建接口实例
    bhc_interface interface;
    
    // 2. 加载配置
    interface.from_json("config.json");
    
    // 3. 设置线程池
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 4. 执行计算
    interface.run();
    
    // 5. 导出结果
    interface.export_result("output");
    
    return 0;
}
```

### 命令行使用

```bash
# JSON 输入
./bellhopLY config.json -json

# ENV 输入
./bellhopLY config.env -env
```

## 依赖项

| 依赖 | 版本 | 说明 |
|------|------|------|
| Eigen | 3.x | 矩阵向量运算 |
| nlohmann/json | 3.x | JSON 解析 |
| C++17 | - | 编译标准 |

## 相关链接

- [DCP 分布式计算平台文档](../../../docs/)
- [Bellhop 使用指南](../../../docs/bellhop-usage-guide.md)
