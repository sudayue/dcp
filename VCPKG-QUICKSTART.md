# Vcpkg 快速开始指南

## 1. 安装 vcpkg

### 方法 1：在线安装（推荐）

```bash
cd /home/ss/workplace/dcp
git clone https://github.com/microsoft/vcpkg.git vcpkg
./vcpkg/bootstrap-vcpkg.sh
```

### 方法 2：离线安装

如果已有 vcpkg 源码或离线包：

```bash
# 解压到项目目录
tar -xzf vcpkg-offline.tar.gz -C /home/ss/workplace/dcp
mv /home/ss/workplace/dcp/vcpkg-* /home/ss/workplace/dcp/vcpkg

# 引导安装
cd /home/ss/workplace/dcp
./vcpkg/bootstrap-vcpkg.sh
```

## 2. 构建项目

### 在线构建（首次需要下载依赖）

```bash
# 清理旧构建
bin/build.sh clean

# Debug 构建
bin/build.sh debug

# 或 Release 构建
bin/build.sh release
```

脚本会自动：
- 检测架构（x86_64 或 arm64）
- 选择对应的 vcpkg triplet
- 使用 vcpkg 编译所有依赖
- 编译 DCP 项目

### 离线构建

如果已有缓存：

```bash
# 查看缓存状态
bin/vcpkg-cache.sh status

# 导入缓存（如果从其他机器复制过来）
bin/vcpkg-cache.sh import x86_64  # 或 arm64

# 禁用下载，强制使用缓存
export VCPKG_DOWNLOAD_MODE=enabled
bin/build.sh debug
```

## 3. 缓存管理

### 导出缓存

```bash
# 导出当前架构缓存
bin/vcpkg-cache.sh export

# 导出指定架构缓存
bin/vcpkg-cache.sh export x86_64
bin/vcpkg-cache.sh export arm64

# 导出双架构缓存（需要在两种架构的机器上分别运行）
bin/vcpkg-cache.sh export all
```

### 查看缓存状态

```bash
bin/vcpkg-cache.sh status
```

输出示例：
```
Vcpkg Cache Status:
===================
✓ x86_64: 2.3G (15234 files)
✗ arm64: Not cached
```

### 清理缓存

```bash
# 清理所有缓存
bin/vcpkg-cache.sh clean

# 清理指定架构缓存
bin/vcpkg-cache.sh clean x86_64
```

## 4. SDK 导出（完全离线环境）

SDK 是独立的工具链目录，包含所有编译好的依赖，可以复制到任何相同架构的机器上使用。

```bash
# 导出当前架构 SDK
bin/vcpkg-export-sdk.sh

# 导出双架构 SDK
bin/vcpkg-export-sdk.sh all
```

导出后会在项目根目录生成：
- `vcpkg-sdk-x86_64/` - x86_64 架构 SDK
- `vcpkg-sdk-arm64/` - arm64 架构 SDK

### 使用 SDK 构建

```bash
# 设置工具链文件
export CMAKE_TOOLCHAIN_FILE=$(pwd)/vcpkg-sdk-x86_64/scripts/buildsystems/vcpkg.cmake

# 正常构建
bin/build.sh debug
```

## 5. 离线环境部署流程

### 场景：在无网络的 arm64 服务器上构建

1. **在有网络的 x86_64 机器上**：
   ```bash
   bin/vcpkg-cache.sh export x86_64
   ```

2. **在有网络的 arm64 机器上**：
   ```bash
   bin/vcpkg-cache.sh export arm64
   ```

3. **复制缓存到离线机器**：
   ```bash
   # 复制 .vcpkg-cache 目录到离线机器
   scp -r .vcpkg-cache user@offline-server:/path/to/dcp/
   ```

4. **在离线 arm64 机器上**：
   ```bash
   # 导入缓存
   bin/vcpkg-cache.sh import arm64
   
   # 禁用下载
   export VCPKG_DOWNLOAD_MODE=enabled
   
   # 构建
   bin/build.sh release
   ```

## 6. 添加新依赖

编辑 `vcpkg.json`，添加依赖名称：

```json
{
  "dependencies": [
    "brpc",
    "gflags",
    "protobuf",
    "leveldb",
    "nlohmann-json",
    "openssl",
    "zlib",
    "yaml-cpp",
    "new-dependency"  // 添加这里
  ]
}
```

然后重新构建：
```bash
bin/build.sh clean
bin/build.sh debug
```

## 7. 故障排查

### 问题：vcpkg 未找到

```
Error: vcpkg not found.
```

解决：
```bash
git clone https://github.com/microsoft/vcpkg.git vcpkg
./vcpkg/bootstrap-vcpkg.sh
```

### 问题：依赖下载失败

检查网络连接，或使用缓存/SDK：
```bash
bin/vcpkg-cache.sh import x86_64
```

### 问题：架构不匹配

确保在对应架构的机器上构建和导出缓存：
- x86_64 机器导出 x86_64 缓存
- arm64 机器导出 arm64 缓存

### 问题：brpc 编译失败

brpc overlay port 可能需要调整。检查：
1. `vcpkg-overlays/brpc/portfile.cmake` 配置
2. brpc 1.16.0 的 SHA512 校验和是否正确

## 8. 文件说明

| 文件/目录 | 说明 |
|----------|------|
| `vcpkg.json` | 依赖声明文件 |
| `vcpkg/` | vcpkg 工具（不提交到 git） |
| `vcpkg-overlays/` | 自定义 ports（brpc 1.16.0） |
| `vcpkg-sdk-*/` | 导出的 SDK（不提交到 git） |
| `.vcpkg-cache/` | 编译缓存（不提交到 git） |
| `bin/vcpkg-cache.sh` | 缓存管理脚本 |
| `bin/vcpkg-export-sdk.sh` | SDK 导出脚本 |
| `bin/build.sh` | 主构建脚本（已集成 vcpkg） |

## 9. 注意事项

1. **跨架构缓存不兼容**：x86_64 和 arm64 缓存必须分别在对应架构的机器上构建
2. **首次构建较慢**：需要编译所有依赖，后续构建会使用缓存
3. **磁盘空间**：完整缓存约 2-3GB，SDK 约 1-2GB
4. **网络要求**：首次构建需要网络下载依赖源码，后续可使用缓存离线构建
