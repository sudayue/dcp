# JSON 输入输出格式

本文档定义 BellhopLY 的 JSON 输入输出格式，包括完整的字段说明和示例。

## 1. 输入 JSON 格式

### 1.1 完整结构

```json
{
  "Title": "Bellhop Example",
  "Freq": {
    "freq": 100.0,
    "Nfreq": 1
  },
  "NumThreads": 4,
  "BeamType": {
    "type": "B",
    "widthType": "None",
    "curvatureType": "S",
    "shiftType": "N"
  },
  "RunType": "Coherent",
  "SourceType": "Point",
  "GridType": "Rectangular",
  "Angles": {
    "Start": -20.0,
    "End": 20.0,
    "Nalpha": 100,
    "isDeg": true
  },
  "Positions": {
    "Sz": [100.0],
    "Rz": {
      "Start": 0.0,
      "End": 500.0,
      "NRz": 51,
      "is_Linspace": true
    },
    "Rr": {
      "Start": 0.0,
      "End": 10000.0,
      "NRr": 101,
      "is_km": true,
      "is_Linspace": true
    }
  },
  "SSP": {
    "interpType": "cLinear",
    "attenUnit": "db_per_lambda",
    "Dim1": {
      "Depth": [0.0, 100.0, 500.0, 1000.0, 5000.0],
      "C": [1500.0, 1495.0, 1485.0, 1490.0, 1520.0],
      "BetaR": [0.0, 0.0, 0.0, 0.0, 0.0],
      "AlphaI": [0.0, 0.0, 0.0, 0.0, 0.0],
      "BetaI": [0.0, 0.0, 0.0, 0.0, 0.0],
      "Density": [1.0, 1.0, 1.0, 1.0, 1.0]
    }
  },
  "Boundary": {
    "Surface": {
      "type": "vacuum",
      "InputType": "None",
      "Shape": {
        "Distance": [],
        "Depth": []
      }
    },
    "Bottom": {
      "type": "halfspace",
      "halfspace": {
        "Depth": 5000.0,
        "AlphaR": 1600.0,
        "AlphaI": 0.0,
        "BetaR": 0.0,
        "BetaI": 0.0,
        "Density": 1.8
      },
      "InputType": "None",
      "Shape": {
        "Distance": [],
        "Depth": []
      }
    }
  }
}
```

### 1.2 字段说明

#### 顶层字段

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| Title | string | 否 | 任务标题 |
| Freq | object | 是 | 频率配置 |
| NumThreads | integer | 否 | 线程数，默认4 |
| BeamType | object | 否 | 波束类型配置 |
| RunType | string | 否 | 运行模式 |
| SourceType | string | 否 | 声源类型 |
| GridType | string | 否 | 网格类型 |
| Angles | object | 是 | 角度配置 |
| Positions | object | 是 | 位置配置 |
| SSP | object | 是 | 声速剖面配置 |
| Boundary | object | 否 | 边界条件配置 |

#### Freq 频率配置

| 字段 | 类型 | 说明 |
|------|------|------|
| freq | number | 单一频率（Hz） |
| Nfreq | integer | 频率数量 |
| freqvec | array | 多频率数组（可选） |

```json
// 单频率
"Freq": {"freq": 100.0, "Nfreq": 1}

// 多频率
"Freq": {"freqvec": [50.0, 100.0, 200.0], "Nfreq": 3}
```

#### BeamType 波束类型

| 字段 | 类型 | 可选值 | 说明 |
|------|------|--------|------|
| type | string | G, g, B, b, S, C, R | 波束类型 |
| widthType | string | F, M, W, C, None | 波束宽度控制 |
| curvatureType | string | D, S, Z | 曲率变化控制 |
| shiftType | string | S, N | 位移类型 |

#### RunType 运行模式

| 值 | 说明 |
|-----|------|
| Ray | 射线模式 |
| EigenRay | 特征声线 |
| Arrivals | 到达结构 |
| Coherent | 相干传播损失 |
| Incoherent | 非相干传播损失 |
| SemiCoherent | 半相干传播损失 |

#### Angles 角度配置

```json
"Angles": {
  "Start": -20.0,      // 起始角度
  "End": 20.0,         // 结束角度
  "Nalpha": 100,       // 角度数
  "isDeg": true        // 是否角度制（false为弧度）
}
```

或直接指定角度数组：

```json
"Angles": {
  "values": [-20.0, -10.0, 0.0, 10.0, 20.0],
  "isDeg": true
}
```

#### Positions 位置配置

```json
"Positions": {
  "Sz": [100.0],       // 声源深度数组（m）
  "Rz": {              // 接收深度
    "Start": 0.0,
    "End": 500.0,
    "NRz": 51,
    "is_Linspace": true
  },
  "Rr": {              // 接收距离
    "Start": 0.0,
    "End": 10000.0,
    "NRr": 101,
    "is_km": true,     // 是否km单位
    "is_Linspace": true
  }
}
```

#### SSP 声速剖面配置

```json
"SSP": {
  "interpType": "cLinear",    // 插值类型
  "attenUnit": "db_per_lambda", // 衰减单位
  "Dim1": {
    "Depth": [0.0, 500.0, 1000.0, 5000.0],
    "C": [1500.0, 1495.0, 1490.0, 1520.0],
    "BetaR": [0.0, 0.0, 0.0, 0.0],
    "AlphaI": [0.0, 0.0, 0.0, 0.0],
    "BetaI": [0.0, 0.0, 0.0, 0.0],
    "Density": [1.0, 1.0, 1.0, 1.0]
  }
}
```

**interpType 可选值**：
- `n2Linear`：N² 线性插值
- `cLinear`：C 线性插值（默认）
- `cPCHIP`：分段三次埃尔米特插值
- `cCubic`：三次样条插值
- `Analytic`：解析模式
- `Quad`：二次逼近

#### Boundary 边界条件配置

```json
"Boundary": {
  "Surface": {
    "type": "vacuum",     // 边界类型
    "InputType": "None",  // 输入类型
    "Shape": {            // 地形（可选）
      "Distance": [],
      "Depth": []
    }
  },
  "Bottom": {
    "type": "halfspace",
    "halfspace": {        // 半空间参数
      "Depth": 5000.0,
      "AlphaR": 1600.0,
      "AlphaI": 0.0,
      "BetaR": 0.0,
      "BetaI": 0.0,
      "Density": 1.8
    },
    "InputType": "None",
    "Shape": {
      "Distance": [],
      "Depth": []
    }
  }
}
```

**边界类型**：
- `vacuum`：真空边界
- `rigid`：刚性边界
- `halfspace`：半空间边界
- `grain`：粒子边界

---

## 2. 输出 JSON 格式

### 2.1 传播损失结果

```json
{
  "caseName": "bellhop-tl-result",
  "status": "SUCCESS",
  "taskId": "task-xxx",
  "freq": 100.0,
  "tl": {
    "sz": [100.0],                    // 声源深度数组
    "rz": [0.0, 10.0, 20.0, ...],    // 接收深度数组
    "rr": [0.0, 100.0, 200.0, ...],  // 接收距离数组
    "values": [[...]]                 // TL值矩阵（dB）
  }
}
```

**TL 值矩阵说明**：
- 维度：`[source_count][depth_count × range_count]`
- 单位：dB（分贝）
- 特殊值：`140.0` 表示无效值（射线未覆盖区域）

### 2.2 射线结果

```json
{
  "caseName": "bellhop-ray-result",
  "status": "SUCCESS",
  "rays": [
    {
      "srcDeclAngle": -20.0,
      "nsteps": 1500,
      "points": [
        {"r": 0.0, "z": 100.0},
        {"r": 1.5, "z": 98.0},
        ...
      ]
    }
  ]
}
```

### 2.3 到达结构结果

```json
{
  "caseName": "bellhop-arr-result",
  "status": "SUCCESS",
  "arrivals": [
    {
      "sourceIndex": 0,
      "receiverIndex": 0,
      "arrivals": [
        {
          "delay": 0.667,
          "amplitude": 0.123,
          "phase": 1.57,
          "nTopBnc": 0,
          "nBotBnc": 1,
          "srcAngle": -5.2,
          "rcvrAngle": 3.1
        }
      ]
    }
  ]
}
```

---

## 3. 多 Case 支持

### 3.1 多频率计算

```json
{
  "bellhopCases": [
    {
      "Title": "50Hz Case",
      "Freq": {"freq": 50.0, "Nfreq": 1},
      ...
    },
    {
      "Title": "100Hz Case",
      "Freq": {"freq": 100.0, "Nfreq": 1},
      ...
    }
  ]
}
```

### 3.2 多配置批量计算

```json
{
  "bellhopCases": [
    {
      "Title": "Shallow Source",
      "Positions": {"Sz": [50.0], ...},
      ...
    },
    {
      "Title": "Deep Source",
      "Positions": {"Sz": [200.0], ...},
      ...
    }
  ]
}
```

---

## 4. DCP 框架输入格式

在 DCP 分布式计算框架中，JSON 输入格式略有不同：

```json
{
  "jobName": "my-tl-job",
  "priority": 1,
  "mode": "C",
  "inputType": "json",
  "inputPayload": {
    "jobName": "my-tl-job",
    "bellhop": {
      "NumThreads": 4,
      "freq": 100.0,
      "RunType": "Coherent",
      "BeamType": "B",
      "SrcDepth": [100.0],
      "RecvDepth": {"Start": 0.0, "End": 500.0, "NRz": 51},
      "RecvRange": {"Start": 0.0, "End": 10000.0, "NRr": 101},
      "SSP": {...},
      "Boundary": {...},
      "Angles": {"Start": -20.0, "End": 20.0, "NumRays": 100}
    }
  },
  "shardCount": 1
}
```

**DCP 特有字段**：

| 字段 | 类型 | 说明 |
|------|------|------|
| jobName | string | 任务名称 |
| priority | integer | 优先级（0-9） |
| mode | string | 计算模式（C/I/S） |
| inputType | string | 输入类型（json/env） |
| inputPayload | object | 实际的 bellhop 配置 |
| shardCount | integer | 分片数量 |
