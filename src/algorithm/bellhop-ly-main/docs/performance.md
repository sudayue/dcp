# 性能与调优

本文档提供 BellhopLY 的性能分析和调优建议。

## 1. 计算量估算

### 1.1 计算量公式

```
总计算量 ≈ 声线数 × 每条声线步数 × 频率数

声线数 = Nalpha × NSz
        = 角度数 × 声源数

每条声线步数 ∝ 最大传播距离 / 步长

声场计算量 ∝ 接收点数 = NRz × NRr
```

### 1.2 典型配置耗时参考

以下数据在 4 核 CPU（Intel i5）环境下测试：

| 配置 | 声线数 | 接收点数 | 线程数 | 耗时 |
|------|--------|----------|--------|------|
| 快速测试 | 50 | 861 (21×41) | 4 | ~6秒 |
| 默认配置 | 100 | 5151 (51×101) | 4 | ~17秒 |
| 中等精度 | 200 | 10201 (101×101) | 4 | ~45秒 |
| 高精度 | 500 | 50601 (101×501) | 4 | ~2分钟 |
| 高精度+多声源 | 500×5 | 50601 | 8 | ~8分钟 |

### 1.3 参数影响分析

| 参数 | 增大时的影响 | 建议 |
|------|--------------|------|
| Nalpha（角度数） | 计算量线性增加 | 根据接收范围调整 |
| NSz（声源数） | 计算量线性增加 | 必要时使用 |
| NRz/NRr（接收点） | 声场计算量增加 | 根据分辨率需求 |
| 最大距离 | 计算量增加 | 设置合理的 Box |
| 频率 | 对计算量影响小 | - |

---

## 2. 线程数配置建议

### 2.1 最优线程数

```cpp
#include <thread>

// 推荐：使用 CPU 核心数
int numThreads = std::thread::hardware_concurrency();

// 对于 CPU 密集型任务，不超过核心数
int numThreads = std::min(std::thread::hardware_concurrency(), 8U);

// 对于混合型任务，可适当增加
int numThreads = std::thread::hardware_concurrency() * 2;
```

### 2.2 线程数与性能关系

```
性能（相对）
    │
    │     ┌───────┬───────┬───────┐
    │    /│       │       │       │\
    │   / │       │       │       │ \
    │  /  │       │       │       │  \
    │ /   │       │       │       │   \
    │/    │       │       │       │    \
    └─────┴───────┴───────┴───────┴────┴───► 线程数
         1       2       4       8    16
    
    线性增长    饱和区    过度竞争区
```

**建议**：
- 4 核 CPU：4-8 线程
- 8 核 CPU：8-12 线程
- 超过核心数 2 倍后性能提升有限

### 2.3 代码示例

```cpp
// 根据任务量动态调整
int estimateOptimalThreads(int numRays, int numReceivers) {
    int cores = std::thread::hardware_concurrency();
    
    // 计算量较小时减少线程数
    if (numRays < 100) {
        return std::min(2, cores);
    }
    
    // 大计算量任务使用全部核心
    return cores;
}

// 使用示例
int numRays = 200;
int numReceivers = 51 * 101;
int threads = estimateOptimalThreads(numRays, numReceivers);

ThreadPool pool(threads);
interface.setThreadPool(pool);
```

---

## 3. 内存使用优化

### 3.1 内存消耗估算

```
射线存储 ≈ Nalpha × NSz × MaxNRayPoints × sizeof(Ray2DPoint)
         ≈ 200 × 1 × 500000 × 120 bytes
         ≈ 12 GB（最坏情况）

声场存储 ≈ NSz × NRz × NRr × sizeof(complex<float>)
         ≈ 1 × 51 × 101 × 8 bytes
         ≈ 40 KB（小规模）
         ≈ 1 × 101 × 501 × 8 bytes
         ≈ 400 KB（大规模）
```

### 3.2 内存优化技巧

#### 减少射线存储

```cpp
// 方法1：增大压缩阈值
// 修改 bhc_params.h
constexpr int MaxN = 5e4;  // 减少最大点数限制

// 方法2：仅保存必要射线
// 设置 iSingle_alpha 跟踪特定角度
```

#### 使用浅拷贝

```cpp
// 深拷贝（默认）- 复制数据
Field_output tl = interface.get_U_AllSources(true);

// 浅拷贝 - 不复制数据，性能更好
Field_output tl = interface.get_U_AllSources(false);

// 或直接使用原始指针
std::complex<float>* data = interface.get_u_AllSources();
```

#### 及时清理

```cpp
// 完成计算后清理结果
interface.run();
interface.export_result("output");
interface.clearResults();  // 释放内存
```

### 3.3 大规模计算建议

对于超大规模计算（如 1000+ 角度，10000+ 接收点）：

1. **分批计算**：将大任务拆分为多个小任务
2. **使用 DCP 分布式框架**：利用多 Worker 并行
3. **减少存储**：仅导出必要结果

---

## 4. 常见问题与解决方案

### 4.1 "Insufficient storage for ray trajectory" 警告

**原因**：射线轨迹存储空间不足

**影响**：不影响 TL 计算结果，仅影响射线可视化

**解决方案**：

```cpp
// 方法1：增大存储空间
// 文件: bhc_params.h
constexpr int MaxNRayPoints = 1000000;  // 增大此值

// 方法2：减少角度数
interface.set_Angle(-15.0, 15.0, 100);  // 减少声线数

// 方法3：限制计算范围
interface.set_Box(5000.0f, 3000.0f);  // 减小 Box
```

### 4.2 计算结果中有大量无效值（140dB）

**原因**：射线未能覆盖所有接收点

**解决方案**：

```cpp
// 方法1：增大角度范围
interface.set_Angle(-30.0, 30.0, 200);  // 扩大角度范围

// 方法2：增加声线数
interface.set_Angle(-20.0, 20.0, 300);  // 增加声线密度

// 方法3：调整接收范围
interface.set_Rr(100.0, 10000.0, 100, true);  // 移除近距离
```

### 4.3 计算速度慢

**排查步骤**：

1. **检查线程数**：
   ```cpp
   std::cout << "Threads: " << interface.getNumThreads() << std::endl;
   ```

2. **检查计算规模**：
   ```cpp
   std::cout << "Rays: " << nAngles * nSources << std::endl;
   std::cout << "Receivers: " << nRz * nRr << std::endl;
   ```

3. **优化建议**：
   - 减少不必要的精度
   - 使用合适的波束类型（B 比 C 快）
   - 确保启用了优化编译（-O3）

### 4.4 内存不足

**症状**：程序崩溃或系统卡顿

**解决方案**：

```cpp
// 1. 减少并行度（每个线程需要独立内存）
ThreadPool pool(2);  // 减少线程数

// 2. 分批处理
for (int batch = 0; batch < numBatches; batch++) {
    // 设置当前批次的参数
    // ...
    interface.run();
    interface.export_result("batch_" + std::to_string(batch));
    interface.clearResults();  // 重要：释放内存
}

// 3. 减少接收点密度
interface.set_Rr(0.0, 10000.0, 51, true);   // 减少距离点
interface.set_Rz(0.0, 500.0, 26);            // 减少深度点
```

### 4.5 结果不连续或有条纹

**原因**：角度间隔过大，声线稀疏

**解决方案**：

```cpp
// 增加声线密度
interface.set_Angle(-20.0, 20.0, 500);  // 更多声线

// 或使用高斯波束
interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
```

---

## 5. 性能测试脚本

```bash
#!/bin/bash
# 性能测试脚本

THREADS=(1 2 4 8)
RAYS=(50 100 200)

for t in "${THREADS[@]}"; do
    for r in "${RAYS[@]}"; do
        echo "Testing with $t threads, $r rays"
        
        # 修改配置文件中的参数
        jq --argjson t "$t" --argjson r "$r" \
           '.NumThreads = $t | .Angles.Nalpha = $r' \
           config.json > temp_config.json
        
        # 计时执行
        time ./bellhopLY temp_config.json -json
        
        echo "---"
    done
done
```

---

## 6. 编译优化

### 6.1 CMake 优化选项

```cmake
# Release 模式
set(CMAKE_BUILD_TYPE Release)

# 编译选项
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -march=native")

# 链接时优化
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
```

### 6.2 预处理器优化

```cpp
// 定义常量避免运行时计算
#define USE_FIXED_SSP_SIZE 101

// 启用 SIMD（如果支持）
#define EIGEN_VECTORIZE
```
