# Vcpkg 依赖管理集成 - 实施总结

## 已完成的工作

### 1. 核心配置文件

#### vcpkg.json
- **位置**: `/home/ss/workplace/dcp/vcpkg.json`
- **作用**: 声明所有项目依赖
- **依赖列表**:
  - brpc
  - gflags
  - protobuf
  - leveldb
  - nlohmann-json
  - openssl
  - zlib
  - yaml-cpp

#### vcpkg-overlays/brpc/
- **位置**: `/home/ss/workplace/dcp/vcpkg-overlays/brpc/`
- **作用**: 自定义 brpc 1.16.0 port
- **文件**:
  - `vcpkg.json` - brpc 元数据
  - `portfile.cmake` - brpc 构建配置

### 2. 构建脚本集成

#### bin/build.sh (已更新)
- 自动检测架构（x86_64/aarch64）
- 设置对应的 vcpkg triplet（x64-linux/arm64-linux）
- 配置二进制缓存
- 使用 vcpkg CMake 工具链
- 禁用旧的 third_party 机制

#### bin/setup-vcpkg.sh (新增)
- 自动下载和安装 vcpkg
- 引导 vcpkg 工具
- 检查安装状态

#### bin/vcpkg-cache.sh (新增)
- 支持 x86_64 和 arm64 双架构缓存
- 命令:
  - `export [arch|all]` - 导出缓存
  - `import [arch]` - 导入缓存
  - `clean [arch|all]` - 清理缓存
  - `status` - 查看缓存状态

#### bin/vcpkg-export-sdk.sh (新增)
- 导出独立 SDK 用于完全离线构建
- 支持双架构（vcpkg-sdk-x86_64/ 和 vcpkg-sdk-arm64/）

### 3. CMake 配置更新

#### cmake/DcpThirdParty.cmake
- 添加 vcpkg 工具链检测
- 使用 vcpkg 时自动跳过 third_party 配置

#### cmake/DcpDependencies.cmake
- 添加 `find_package(nlohmann_json REQUIRED)`
- 创建 `dcp::nlohmann_json` 别名目标

#### src/master/CMakeLists.txt
- 添加 `dcp::nlohmann_json` 链接依赖

### 4. 项目配置

#### .gitignore (已更新)
```
vcpkg/
vcpkg-overlays/
vcpkg-sdk-*/
.vcpkg-cache/
!vcpkg.json
```

### 5. 文档

#### VCPKG-QUICKSTART.md (新增)
完整的使用指南，包括：
- vcpkg 安装方法（在线/离线）
- 构建命令
- 缓存管理
- SDK 导出和使用
- 离线环境部署流程
- 故障排查

---

## 下一步操作

### 必须执行的步骤

#### 1. 安装 vcpkg

**方式 A - 使用安装脚本（推荐）**:
```bash
cd /home/ss/workplace/dcp
bin/setup-vcpkg.sh
```

**方式 B - 手动安装**:
```bash
cd /home/ss/workplace/dcp
git clone https://github.com/microsoft/vcpkg.git vcpkg
./vcpkg/bootstrap-vcpkg.sh
```

#### 2. 更新 vcpkg.json 的 baseline

安装 vcpkg 后，获取实际的 commit hash：
```bash
cd vcpkg
git rev-parse HEAD
```

然后更新 `vcpkg.json` 中的 `builtin-baseline` 字段。

#### 3. 首次构建（在线）

```bash
# 清理旧构建
bin/build.sh clean

# 构建项目（会自动下载和编译所有依赖）
bin/build.sh debug
```

首次构建可能需要 30-60 分钟，因为需要编译 brpc 等大型依赖。

#### 4. 导出缓存

构建成功后，导出缓存用于离线环境：

```bash
# 查看缓存状态
bin/vcpkg-cache.sh status

# 导出当前架构缓存
bin/vcpkg-cache.sh export

# 或导出 SDK
bin/vcpkg-export-sdk.sh
```

---

## 架构说明

### 依赖管理流程

```
vcpkg.json (声明依赖)
    ↓
vcpkg install (下载源码)
    ↓
vcpkg build (编译依赖)
    ↓
.vcpkg-cache/ (缓存编译结果)
    ↓
CMake + vcpkg.cmake (使用依赖构建项目)
```

### 双架构支持

| 架构 | Triplet | 缓存目录 | SDK 目录 |
|------|---------|---------|---------|
| x86_64 | x64-linux | .vcpkg-cache/x86_64/ | vcpkg-sdk-x86_64/ |
| arm64 | arm64-linux | .vcpkg-cache/arm64/ | vcpkg-sdk-arm64/ |

**重要**: 必须在对应架构的机器上构建和导出缓存，vcpkg 不支持交叉编译缓存。

### 离线构建方案

#### 方案 1: 使用缓存（推荐用于开发）
```bash
# 导入缓存
bin/vcpkg-cache.sh import x86_64

# 禁用下载
export VCPKG_DOWNLOAD_MODE=enabled

# 构建
bin/build.sh debug
```

#### 方案 2: 使用 SDK（推荐用于部署）
```bash
# 设置工具链
export CMAKE_TOOLCHAIN_FILE=$(pwd)/vcpkg-sdk-x86_64/scripts/buildsystems/vcpkg.cmake

# 构建
bin/build.sh release
```

---

## 与旧系统的对比

| 特性 | 旧系统 (third_party) | 新系统 (vcpkg) |
|------|---------------------|----------------|
| 依赖管理 | 手动维护二进制 | 自动下载编译 |
| 版本控制 | 手动更新 | vcpkg.json 声明 |
| 多架构支持 | 需要手动放置 | 自动处理 |
| 离线构建 | 需要预置文件 | 缓存/SDK 支持 |
| 添加依赖 | 复杂 | 简单（改 vcpkg.json） |
| 可复现性 | 依赖手动同步 | baseline 固定版本 |

---

## 注意事项

1. **brpc overlay**: 当前使用占位 SHA512，首次使用时需要更新为实际值
2. **网络要求**: 首次构建需要网络下载依赖源码
3. **磁盘空间**: 
   - vcpkg 工具: ~500MB
   - 依赖缓存: ~2-3GB
   - SDK: ~1-2GB
4. **构建时间**: 首次构建约 30-60 分钟（依赖编译）
5. **nlohmann-json**: 主项目使用 vcpkg 版本，算法模块保留内置版本

---

## 文件清单

### 新增文件
- `vcpkg.json` - 依赖声明
- `vcpkg-overlays/brpc/vcpkg.json` - brpc overlay 元数据
- `vcpkg-overlays/brpc/portfile.cmake` - brpc 构建配置
- `bin/setup-vcpkg.sh` - vcpkg 安装脚本
- `bin/vcpkg-cache.sh` - 缓存管理脚本
- `bin/vcpkg-export-sdk.sh` - SDK 导出脚本
- `VCPKG-QUICKSTART.md` - 快速开始指南
- `VCPKG-INTEGRATION-SUMMARY.md` - 本文档

### 修改文件
- `bin/build.sh` - 集成 vcpkg 工具链
- `cmake/DcpThirdParty.cmake` - 添加 vcpkg 检测
- `cmake/DcpDependencies.cmake` - 添加 nlohmann_json
- `src/master/CMakeLists.txt` - 链接 nlohmann_json
- `.gitignore` - 忽略 vcpkg 相关文件

---

## 测试清单

- [ ] 安装 vcpkg (`bin/setup-vcpkg.sh`)
- [ ] 在线构建测试 (`bin/build.sh debug`)
- [ ] 缓存导出测试 (`bin/vcpkg-cache.sh export`)
- [ ] 缓存导入测试 (`bin/vcpkg-cache.sh import`)
- [ ] SDK 导出测试 (`bin/vcpkg-export-sdk.sh`)
- [ ] 离线构建测试 (禁用网络后构建)
- [ ] arm64 架构测试 (在 arm64 机器上)

---

## 联系与支持

如遇到问题，请参考：
1. `VCPKG-QUICKSTART.md` - 详细使用指南
2. vcpkg 官方文档: https://vcpkg.io/
3. 项目文档: `docs/` 目录
