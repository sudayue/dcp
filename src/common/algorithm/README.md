# algorithm — 算法注册表

提供单机模式下的编译时静态算法注册机制。

## 关键文件

| 文件 | 职责 |
|------|------|
| `AlgorithmRegistry.h` / `.cpp` | 静态算法注册表，`Register(name, info)` + `GetAlgorithm(name)` |

## 注册方式

```cpp
static AlgorithmRegistrar g_registrar("my-algo", MakeMyAlgoInfo());
```

通过静态全局对象的构造函数在 `main()` 之前完成注册。

## 文档

- [docs/plugin-architecture.md](../../../docs/plugin-architecture.md) §9 单机模式架构
- [docs/developer-guide.md](../../../docs/developer-guide.md) §3.7 支持单机模式
