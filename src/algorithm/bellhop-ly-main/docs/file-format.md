# 输入输出文件格式

本文档详细说明 BellhopLY 的输入输出文件格式，包括 ENV 文件格式和各类输出文件的详细结构。

## 1. 输入文件格式

### 1.1 ENV 文件格式（Bellhop 标准）

ENV 文件是 Bellhop 的传统输入格式，采用固定格式的文本文件。

#### 文件结构

```
'Title'
freq NMedia
SSP_Type NPts
z(1) c(1) [rho(1) alphaI(1) betaR(1) betaI(1)]
z(2) c(2) [rho(2) alphaI(2) betaR(2) betaI(2)]
...
z(N) c(N) [rho(N) alphaI(N) betaR(N) betaI(N)]
Depth_Bottom AlphaR_Bottom [AlphaI_Bottom BetaR_Bottom BetaI_Bottom Rho_Bottom]
Depth_Surface AlphaR_Surface [AlphaI_Surface BetaR_Surface BetaI_Surface Rho_Surface]
NSz Sz(1) Sz(2) ... Sz(NSz)
NRz NRr
Rz(1) Rz(2) ... Rz(NRz)
Rr(1) Rr(2) ... Rr(NRr)
RunType BeamType [NAlpha Alpha(1) ... Alpha(NAlpha)]
```

#### 字段说明

| 字段 | 类型 | 说明 |
|------|------|------|
| Title | string | 任务标题（单引号包围） |
| freq | float | 频率（Hz） |
| NMedia | int | 介质层数（通常为1） |
| SSP_Type | char | 声速剖面插值类型：N/C/S/P/A/Q |
| NPts | int | 声速剖面点数 |
| z | float | 深度（m） |
| c | float | 声速（m/s） |
| rho | float | 密度（g/cm³，可选） |
| alphaI | float | 衰减系数（可选） |
| betaR/betaI | float | 横波参数（可选） |
| Depth_Bottom | float | 海底深度（m） |
| AlphaR_Bottom | float | 海底纵波声速（m/s） |
| Rho_Bottom | float | 海底密度（g/cm³） |
| NSz | int | 声源数量 |
| Sz | float | 声源深度数组（m） |
| NRz | int | 接收深度数量 |
| NRr | int | 接收距离数量 |
| Rz | float | 接收深度数组（m） |
| Rr | float | 接收距离数组（km） |
| RunType | char | 运行模式：R/A/E/C/I/S |
| BeamType | char | 波束类型：G/g/B/b/S/C/R |
| NAlpha | int | 声线数量 |
| Alpha | float | 声线角度数组（度） |

#### SSP 插值类型

| 类型 | 说明 |
|------|------|
| N | N² 线性插值 |
| C | C 线性插值（默认） |
| S | 三次样条插值 |
| P | PCHIP 插值 |
| A | 解析模式 |
| Q | 二次逼近 |

#### 运行模式

| 类型 | 说明 |
|------|------|
| R | 射线模式 |
| A | 到达结构 |
| E | 特征声线 |
| C | 相干传播损失 |
| I | 非相干传播损失 |
| S | 半相干传播损失 |

#### ENV 文件示例

```
'Munk profile - 50 Hz'
50.0 1
'C' 2
0.0 1500.0 /
5000.0 1500.0 /
5000.0 1600.0 0.0 0.0 0.0 1.8
0.0 0.0 0.0 0.0 0.0 1.0
1
100.0
51 101
0.0 10.0 20.0 ... 500.0
0.0 0.1 0.2 ... 10.0
'C' 'B' 100 -20.0 20.0
```

### 1.2 JSON 文件格式

JSON 格式更灵活易读，详见 [JSON 格式文档](json-format.md)。

---

## 2. 输出文件概览

### 2.1 按运行模式分类

| 运行模式 | 输出文件 |
|----------|----------|
| Ray（射线模式） | `_ray.txt`, `_raycolor.txt` |
| Arrivals（到达结构） | `.arr` |
| Coherent/Incoherent/SemiCoherent（传播损失） | `_tlt.txt` 或 `_PRe.txt`/`_PIm.txt` |
| EigenRay（特征声线） | `_eigenray.txt` |

### 2.2 文件后缀说明

| 后缀 | 格式 | 说明 |
|------|------|------|
| `_ray.txt` | 文本 | 射线轨迹坐标 |
| `_raycolor.txt` | 文本 | 射线分类信息 |
| `_tlt.txt` | 文本 | 传播损失值 |
| `_PRe.txt` | 文本 | 声压实部 |
| `_PIm.txt` | 文本 | 声压虚部 |
| `.shd` | 二进制 | Bellhop 标准声压场格式 |
| `.arr` | 文本 | 到达结构信息 |
| `_V.bin` | 二进制 | 垂直振速 |
| `_H.bin` | 二进制 | 水平振速 |
| `_eigenray.txt` | 文本 | 特征声线信息 |

---

## 3. 射线输出文件

### 3.1 `_ray.txt` - 射线轨迹坐标

存储所有射线的轨迹点坐标。

**格式**：
```
r1,z1
r2,z2
r3,z3
...

r1,z1
r2,z2
...
```

**字段说明**：
- `r`：距离（m）
- `z`：深度（m）
- 每条射线连续写入，射线之间用空行分隔

**读取示例（Python）**：
```python
def read_ray_file(filename):
    rays = []
    current_ray = []
    
    with open(filename, 'r') as f:
        for line in f:
            line = line.strip()
            if not line:
                if current_ray:
                    rays.append(current_ray)
                    current_ray = []
            else:
                r, z = map(float, line.split(','))
                current_ray.append((r, z))
        
        if current_ray:
            rays.append(current_ray)
    
    return rays
```

### 3.2 `_raycolor.txt` - 射线分类信息

存储射线的分类信息，用于区分不同类型的射线。

**格式**：
```
+NRays
;rayIndex
bounceType
;rayIndex
bounceType
...
```

**字段说明**：
- `+NRays`：射线总数
- `;rayIndex`：射线索引（从0开始）
- `bounceType`：反弹类型
  - `0`：直达声线（无反射）
  - `1`：海面反射声线
  - `2`：海底反射声线
  - `3`：混合反射声线

**读取示例（Python）**：
```python
def read_raycolor_file(filename):
    rays_info = []
    
    with open(filename, 'r') as f:
        lines = f.readlines()
    
    i = 0
    while i < len(lines):
        line = lines[i].strip()
        if line.startswith('+'):
            n_rays = int(line[1:])
        elif line.startswith(';'):
            ray_index = int(line[1:])
            bounce_type = int(lines[i+1].strip())
            rays_info.append({
                'index': ray_index,
                'bounce_type': bounce_type
            })
            i += 1
        i += 1
    
    return rays_info
```

---

## 4. 传播损失输出文件

### 4.1 `_tlt.txt` - 传播损失

存储各接收点的传播损失值。

**格式**：
```
TL_11,TL_12,TL_13,...,TL_1NRr
TL_21,TL_22,TL_23,...,TL_2NRr
...
TL_NRz1,TL_NRz2,...,TL_NRzNRr
```

**字段说明**：
- 每行对应一个接收深度
- 每列对应一个接收距离
- 单位：dB
- 特殊值：`140.0` 通常表示无效值（射线未覆盖区域）

**数据布局**：
```
         Rr[0]   Rr[1]   Rr[2]   ...  Rr[NRr-1]
Rz[0]    TL_00   TL_01   TL_02   ...  TL_0N
Rz[1]    TL_10   TL_11   TL_12   ...  TL_1N
Rz[2]    TL_20   TL_21   TL_22   ...  TL_2N
...
Rz[N-1]  TL_M0   TL_M1   TL_M2   ...  TL_MN
```

**读取示例（Python）**：
```python
import numpy as np

def read_tlt_file(filename):
    tl_matrix = []
    with open(filename, 'r') as f:
        for line in f:
            values = [float(x) for x in line.strip().split(',') if x]
            if values:
                tl_matrix.append(values)
    return np.array(tl_matrix)
```

### 4.2 `_PRe.txt` / `_PIm.txt` - 声压实部/虚部

存储复声压的实部和虚部，用于需要原始声压数据的场景。

**格式**：与 `_tlt.txt` 相同，CSV 格式

**计算传播损失**：
```python
import numpy as np

def compute_tl(pre_file, pim_file):
    pre = np.loadtxt(pre_file, delimiter=',')
    pim = np.loadtxt(pim_file, delimiter=',')
    pressure = pre + 1j * pim
    tl = -20 * np.log10(np.abs(pressure) + 1e-10)
    return tl
```

### 4.3 `.shd` - Bellhop 标准声压场格式

二进制格式，兼容 Bellhop Fortran 版本输出。

**文件结构**：
```
[Header]
  - PlotType (char[10])
  - LRecl (int): 记录长度
  - Atten (float): 衰减系数
  
[Dimension Info]
  - Nfreq, Ntheta, NSx, NSy, NSz (int)
  - freq[], theta[], Sx[], Sy[], Sz[] (float arrays)
  
[Receiver Grid]
  - NRz, NRr (int)
  - Rz[], Rr[] (float arrays)
  
[Pressure Data]
  - 复声压数据 (float[2] per point)
```

**读取示例（Python）**：
```python
import numpy as np
import struct

def read_shd_file(filename):
    with open(filename, 'rb') as f:
        # 读取头信息
        plot_type = f.read(10).decode('ascii').strip()
        recl = struct.unpack('i', f.read(4))[0]
        atten = struct.unpack('f', f.read(4))[0]
        
        # ... 继续读取维度和数据
        
    return pressure_data
```

---

## 5. 到达结构输出文件

### 5.1 `.arr` - 到达信息

存储每个接收点的射线到达信息。

**格式**：
```
'2D'
freq
NSz Sz[0] Sz[1] ... Sz[NSz-1]
NRz Rz[0] Rz[1] ... Rz[NRz-1]
NRr Rr[0] Rr[1] ... Rr[NRr-1]
nArr
A  Phase  delay_real  delay_imag  SrcDeclAngle  RcvrDeclAngle  NTopBnc  NBotBnc
A  Phase  delay_real  delay_imag  SrcDeclAngle  RcvrDeclAngle  NTopBnc  NBotBnc
...
nArr
...
```

**字段说明**：

| 字段 | 类型 | 说明 |
|------|------|------|
| '2D' | string | 维度标识 |
| freq | float | 频率（Hz） |
| NSz | int | 声源数量 |
| Sz[] | float | 声源深度数组（m） |
| NRz | int | 接收深度数量 |
| Rz[] | float | 接收深度数组（m） |
| NRr | int | 接收距离数量 |
| Rr[] | float | 接收距离数组（km） |
| nArr | int | 该位置到达射线数 |
| A | float | 幅度 |
| Phase | float | 相位（度，0-360） |
| delay_real | float | 时延实部（s） |
| delay_imag | float | 时延虚部（s） |
| SrcDeclAngle | float | 声源掠射角（度） |
| RcvrDeclAngle | float | 接收器掠射角（度） |
| NTopBnc | int | 海面反弹次数 |
| NBotBnc | int | 海底反弹次数 |

**读取示例（Python）**：
```python
def read_arr_file(filename):
    arrivals = {}
    
    with open(filename, 'r') as f:
        lines = f.readlines()
    
    idx = 0
    
    # 读取维度
    dim = lines[idx].strip().strip("'")
    idx += 1
    
    # 读取频率
    freq = float(lines[idx].strip())
    idx += 1
    
    # 读取声源深度
    sz_line = list(map(float, lines[idx].strip().split()))
    nsz = int(sz_line[0])
    sz = sz_line[1:]
    idx += 1
    
    # 读取接收深度
    rz_line = list(map(float, lines[idx].strip().split()))
    nrz = int(rz_line[0])
    rz = rz_line[1:]
    idx += 1
    
    # 读取接收距离
    rr_line = list(map(float, lines[idx].strip().split()))
    nrr = int(rr_line[0])
    rr = rr_line[1:]
    idx += 1
    
    # 读取各位置的到达信息
    all_arrivals = []
    while idx < len(lines):
        narr = int(lines[idx].strip())
        idx += 1
        
        pos_arrivals = []
        for _ in range(narr):
            arr_line = lines[idx].strip().split()
            arrival = {
                'amplitude': float(arr_line[0]),
                'phase': float(arr_line[1]),
                'delay_real': float(arr_line[2]),
                'delay_imag': float(arr_line[3]),
                'src_angle': float(arr_line[4]),
                'rcvr_angle': float(arr_line[5]),
                'n_top_bnc': int(arr_line[6]),
                'n_bot_bnc': int(arr_line[7])
            }
            pos_arrivals.append(arrival)
            idx += 1
        
        all_arrivals.append(pos_arrivals)
    
    return {
        'freq': freq,
        'sz': sz,
        'rz': rz,
        'rr': rr,
        'arrivals': all_arrivals
    }
```

---

## 6. 振速输出文件

### 6.1 `_V.bin` - 垂直振速

二进制格式存储垂直振速数据。

**文件结构**：
```
Offset  Type      Size    Description
------  --------  ------  -----------
0       double    8       频率 (freq)
8       int       4       声源数 (NSz)
12      int       4       接收深度数 (NRz)
16      int       4       接收距离数 (NRr)
20      int       4       Sz数组长度
24      double[]  8*N     Sz数组
24+8N   int       4       Rz数组长度
28+8N   double[]  8*M     Rz数组
...     int       4       Rr数组长度
...     double[]  8*K     Rr数组
...     complex   8*L     振速数据 (float real + float imag)
```

### 6.2 `_H.bin` - 水平振速

格式与 `_V.bin` 完全相同，存储水平振速数据。

**读取示例（Python）**：
```python
import numpy as np
import struct

def read_velocity_bin(filename):
    with open(filename, 'rb') as f:
        # 读取基本信息
        freq = struct.unpack('d', f.read(8))[0]
        nsz = struct.unpack('i', f.read(4))[0]
        nrz = struct.unpack('i', f.read(4))[0]
        nrr = struct.unpack('i', f.read(4))[0]
        
        # 读取 Sz
        sz_size = struct.unpack('i', f.read(4))[0]
        sz = struct.unpack(f'{sz_size}d', f.read(sz_size * 8))
        
        # 读取 Rz
        rz_size = struct.unpack('i', f.read(4))[0]
        rz = struct.unpack(f'{rz_size}d', f.read(rz_size * 8))
        
        # 读取 Rr
        rr_size = struct.unpack('i', f.read(4))[0]
        rr = struct.unpack(f'{rr_size}d', f.read(rr_size * 8))
        
        # 读取振速数据
        data_size = nsz * nrz * nrr
        raw_data = f.read(data_size * 8)  # complex<float> = 8 bytes
        velocity = np.frombuffer(raw_data, dtype='complex64')
        velocity = velocity.reshape((nsz, nrz, nrr))
    
    return {
        'freq': freq,
        'sz': np.array(sz),
        'rz': np.array(rz),
        'rr': np.array(rr),
        'velocity': velocity
    }
```

---

## 7. 特征声线输出文件

### 7.1 `_eigenray.txt` - 特征声线信息

存储连接声源和接收点的特征声线信息。

**格式**：与 `.arr` 文件类似，但只包含命中接收点的射线。

---

## 8. 输出文件自动选择

调用 `export_result(filename)` 时，根据运行模式自动选择输出文件：

| 运行模式 | 自动输出 |
|----------|----------|
| Ray | `filename_ray.txt`, `filename_raycolor.txt` |
| Arrivals | `filename.arr` |
| Coherent/Incoherent/SemiCoherent | `filename_tlt.txt` 或 `filename_PRe.txt`/`filename_PIm.txt` |
| EigenRay | `filename_eigenray.txt` |

**代码示例**：
```cpp
// 根据运行模式自动输出
interface.export_result("output");

// 手动指定输出类型
interface.export_ray("output");           // 射线
interface.export_tlt("output");           // 传播损失
interface.export_Arrivals("output.arr");  // 到达结构
```
