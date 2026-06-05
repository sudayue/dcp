#!/bin/bash
# DCP Standalone Docker 安装脚本
# 从分发包加载镜像并引导用户完成部署
#
# 用法:
#   ./docker/install.sh <image-package.tar.gz>
#   ./docker/install.sh --from-image dcp-standalone:latest
#
# 支持两种来源:
#   1. 从 docker/package.sh 生成的 tar.gz 分发包
#   2. 从本地已构建的镜像（--from-image）

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------
SOURCE=""
IMAGE_TAG="dcp-standalone:latest"
COMPOSE_FILE="${PROJECT_DIR}/docker/docker-compose.standalone.yml"
CONFIG_FILE=""
PREFIX="/opt/dcp"
PORT="8710"

usage() {
    cat <<'EOF'
用法:
  ./install.sh <package.tar.gz> [--start]           从分发包安装（推荐）
  ./install.sh --from-image <tag> [--start]          从本地镜像安装

选项:
  --prefix DIR        安装目录（默认: /opt/dcp）
  --port PORT         服务端口（默认: 8710）
  --config FILE       dcp.yaml 配置文件路径
  --start             安装后自动启动容器

示例:
  ./install.sh dcp-standalone-docker-1.0.0-amd64.tar.gz --start
  ./install.sh --from-image dcp-standalone:test --start
EOF
}

FROM_IMAGE=false
START=false

while [[ $# -gt 0 ]]; do
    case "$1" in
        --from-image)
            FROM_IMAGE=true
            # --from-image 后面紧跟镜像标签（如 dcp-standalone:latest-amd64）
            if [[ -n "${2:-}" && ! "${2}" =~ ^- ]]; then
                IMAGE_TAG="$2"
                shift
            fi
            shift
            ;;
        --tag)
            IMAGE_TAG="$2"
            shift 2
            ;;
        --port)
            PORT="$2"
            shift 2
            ;;
        --prefix)
            PREFIX="$2"
            shift 2
            ;;
        --config)
            CONFIG_FILE="$2"
            shift 2
            ;;
        --start)
            START=true
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "未知参数: $1"
            usage
            exit 1
            ;;
        *)
            SOURCE="$1"
            shift
            ;;
    esac
done

echo "=== DCP Standalone Docker 安装 ==="
echo "  安装目录: ${PREFIX}"
echo ""

# ---------------------------------------------------------------------------
# Step 1: 加载镜像
# ---------------------------------------------------------------------------
if [[ "${FROM_IMAGE}" == "true" ]]; then
    echo "1. 使用本地镜像: ${IMAGE_TAG}"
    if ! docker image inspect "${IMAGE_TAG}" &>/dev/null; then
        echo "❌ 镜像 ${IMAGE_TAG} 不存在"
        echo "   请先运行: ./docker/build.sh --tag ${IMAGE_TAG}"
        exit 1
    fi
else
    if [[ -z "${SOURCE}" ]]; then
        echo "❌ 请指定分发包路径，或使用 --from-image"
        usage
        exit 1
    fi
    if [[ ! -f "${SOURCE}" ]]; then
        echo "❌ 分发包不存在: ${SOURCE}"
        exit 1
    fi

	    echo "1. 加载 Docker 镜像..."
	    # 分发包结构：外层 tar.gz 内含 dcp-standalone.tar.gz（Docker 镜像）
	    _pkg_dir="$(mktemp -d)"
	    tar xzf "${SOURCE}" -C "${_pkg_dir}"
	    # 在解压后的包内查找 Docker 镜像 tarball
	    _img_tarball="$(find "${_pkg_dir}" -maxdepth 2 -name '*.tar.gz' -o -name '*.tar' | head -n 1)"
    if [[ -z "${_img_tarball}" ]]; then
        echo "❌ 分发包中未找到 Docker 镜像文件"
        rm -rf "${_pkg_dir}"
        exit 1
    fi
    _load_output="$(gunzip -c "${_img_tarball}" | docker load 2>&1)"
    echo "${_load_output}"
    # 自动检测实际加载的镜像标签
    _detected_tag="$(echo "${_load_output}" | sed -n 's/.*Loaded image: //p')"
    if [[ -n "${_detected_tag}" ]]; then
        IMAGE_TAG="${_detected_tag}"
    fi
    echo "   镜像已加载: ${IMAGE_TAG}"
    # 预置的 plugin_zips（如运维人员预先放入的 ZIP 插件包）
    if [[ -d "${_pkg_dir}"/*/plugin_zips ]] && [[ -n "$(ls -A "${_pkg_dir}"/*/plugin_zips/ 2>/dev/null)" ]]; then
        _pkg_root="$(echo "${_pkg_dir}"/*/)"
        mkdir -p "${PREFIX}/plugin_zips"
        cp -r "${_pkg_root}plugin_zips/"* "${PREFIX}/plugin_zips/" 2>/dev/null || true
        echo "   已复制预置插件 ZIP: $(ls "${PREFIX}/plugin_zips/" 2>/dev/null | tr '\n' ' ')"
    fi
    rm -rf "${_pkg_dir}"
fi
echo ""

# ---------------------------------------------------------------------------
# Step 2: 准备目录
# ---------------------------------------------------------------------------
echo "2. 准备数据目录..."
mkdir -p "${PREFIX}"/{bin,conf,plugins,plugin_zips,logs}
echo "   数据目录: ${PREFIX}"
echo "   ├── bin/         运维脚本"
echo "   ├── conf/        配置文件"
echo "   ├── plugins/     插件目录（原生 + ZIP 解压目标）"
echo "   ├── plugin_zips/ ZIP 插件包（放入即加载）"
echo "   └── logs/        日志输出"
echo ""

# ---------------------------------------------------------------------------
# Step 3: 配置文件
# ---------------------------------------------------------------------------
echo "3. 配置文件..."
if [[ -n "${CONFIG_FILE}" && -f "${CONFIG_FILE}" ]]; then
    cp "${CONFIG_FILE}" "${PREFIX}/conf/dcp.yaml"
    echo "   已复制: ${CONFIG_FILE} -> ${PREFIX}/conf/dcp.yaml"
elif [[ ! -f "${PREFIX}/conf/dcp.yaml" ]]; then
    if [[ -f "${PROJECT_DIR}/config/dcp.yaml" ]]; then
        cp "${PROJECT_DIR}/config/dcp.yaml" "${PREFIX}/conf/dcp.yaml"
        echo "   已使用默认配置: ${PREFIX}/conf/dcp.yaml"
    fi
else
    echo "   配置文件已存在，跳过"
fi
echo ""

# ---------------------------------------------------------------------------
# Step 4: 生成运维脚本 dcp-ctl
# ---------------------------------------------------------------------------
echo "4. 生成运维脚本..."

PREFIX="${PREFIX}" PORT="${PORT}" IMAGE_TAG="${IMAGE_TAG}" \
    envsubst '${PREFIX} ${PORT} ${IMAGE_TAG}' \
    < "${SCRIPT_DIR}/dcp-ctl.sh" \
    > "${PREFIX}/bin/dcp-ctl"

chmod +x "${PREFIX}/bin/dcp-ctl"
echo "   已生成: ${PREFIX}/bin/dcp-ctl"

# 创建软链到 /usr/local/bin
if [[ -w /usr/local/bin ]] || [[ -w /usr/local ]]; then
    ln -sf "${PREFIX}/bin/dcp-ctl" /usr/local/bin/dcp-ctl
    echo "   软链已创建: /usr/local/bin/dcp-ctl -> ${PREFIX}/bin/dcp-ctl"
else
    echo "   ⚠ 无权限写入 /usr/local/bin，跳过软链创建"
    echo "   请手动执行: sudo ln -sf ${PREFIX}/bin/dcp-ctl /usr/local/bin/dcp-ctl"
fi
echo ""

# ---------------------------------------------------------------------------
# Step 5: 启动
# ---------------------------------------------------------------------------
echo "5. 启动容器..."

if [[ "${START}" == "true" ]]; then
    # 先停止并删除已有容器
    docker rm -f dcp-standalone 2>/dev/null || true

    docker run -d \
        --name dcp-standalone \
        --restart unless-stopped \
        -p "${PORT}:8710" \
        -v "${PREFIX}/conf/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro" \
        -v "${PREFIX}/plugins:/opt/dcp/plugins:rw" \
        -v "${PREFIX}/plugin_zips:/opt/dcp/plugin_zips:rw" \
        -v "${PREFIX}/logs:/opt/dcp/logs" \
        -v /etc/localtime:/etc/localtime:ro \
        "${IMAGE_TAG}"

    sleep 2

    if docker ps --filter name=dcp-standalone --format '{{.Names}}' | grep -q dcp-standalone; then
        echo "   ✅ 容器已启动"
        echo "   端口: ${PORT} -> 8710"
        echo "   日志: docker logs -f dcp-standalone"
    else
        echo "   ❌ 容器启动失败，查看日志:"
        docker logs dcp-standalone 2>/dev/null || true
    fi
else
    echo "   使用以下命令启动容器："
    echo ""
    echo "   dcp-ctl start"
    echo ""
    echo "   或手动执行:"
    echo "   docker run -d \\"
    echo "       --name dcp-standalone \\"
    echo "       --restart unless-stopped \\"
    echo "       -p ${PORT}:8710 \\"
    echo "       -v ${PREFIX}/conf/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro \\"
    echo "       -v ${PREFIX}/plugins:/opt/dcp/plugins:rw \\"
    echo "       -v ${PREFIX}/plugin_zips:/opt/dcp/plugin_zips:rw \\"
    echo "       -v ${PREFIX}/logs:/opt/dcp/logs \\"
    echo "       -v /etc/localtime:/etc/localtime:ro \\"
    echo "       ${IMAGE_TAG}"
    echo ""
fi

echo ""
echo "=== 安装完成 ==="
echo "运维命令: dcp-ctl {start|stop|restart|status|logs|install|uninstall}"
echo "验证:     curl http://localhost:${PORT}/status"
echo "日志:     dcp-ctl logs -f"
