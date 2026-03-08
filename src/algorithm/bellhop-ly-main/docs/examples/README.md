# BellhopLY 示例代码

本目录包含 BellhopLY 的示例代码和编译脚本，用于验证 API 使用方法和学习集成方式。

## 目录结构

```
examples/
├── README.md        # 本文件
├── src/             # 示例源码目录
│   └── test_examples.cpp  # API 编译验证测试
├── build/           # 编译输出目录
│   └── test_examples.o    # 编译产物
└── scripts/         # 脚本目录
    └── build.sh     # 编译脚本
```

## 快速开始

### 编译示例代码

```bash
# 进入脚本目录
cd docs/examples/scripts

# 执行编译脚本
./build.sh
```

### 手动编译

```bash
# 从项目根目录执行
g++ -std=c++17 \
    -I./include \
    -I./eigen \
    -I. \
    -c docs/examples/src/test_examples.cpp \
    -o docs/examples/build/test_examples.o
```

## 示例代码说明

### test_examples.cpp

API 编译验证测试，覆盖以下功能：

| 测试项 | 说明 |
|--------|------|
| 构造函数 | 默认构造和带线程池构造 |
| 频率设置 | 单频率和多频率设置 |
| 角度设置 | 等间距和自定义角度数组 |
| 位置设置 | 声源深度、接收距离和深度 |
| SSP 设置 | 一维声速剖面设置 |
| 边界条件 | 表面和底部边界条件 |
| 运行模式 | 运行模式和波束类型 |
| 地形设置 | ATI/BTY 地形配置 |
| 结果获取 | 参数、输出、声场数据获取 |
| 导出方法 | 各种输出文件导出 |

## 依赖项

编译示例代码需要以下依赖：

| 依赖 | 路径 | 说明 |
|------|------|------|
| bhc_interface.h | `include/` | 核心接口头文件 |
| bhc_params.h | `include/` | 参数定义头文件 |
| ThreadPool.h | `include/` | 线程池头文件 |
| Eigen | `eigen/` | 矩阵运算库 |
| nlohmann/json | `nlohmann/` | JSON 解析库 |

## 编译选项说明

| 选项 | 说明 |
|------|------|
| `-std=c++17` | 使用 C++17 标准 |
| `-I./include` | 包含项目头文件 |
| `-I./eigen` | 包含 Eigen 库 |
| `-I.` | 包含项目根目录（nlohmann/json） |

## 扩展示例

如需添加新的示例代码：

1. 在 `src/` 目录下创建新的 `.cpp` 文件
2. 在 `scripts/build.sh` 中添加编译命令
3. 更新本 README 文件

## 相关文档

- [API 参考](../api-reference.md)
- [使用示例](../examples.md)
- [配置说明](../configuration.md)
