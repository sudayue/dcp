#!/usr/bin/env bash
# =============================================================================
# DCP Standalone Docker 运维脚本（薄封装）
# =============================================================================
# 与 dcpctl 接口对齐，管理 Docker 容器生命周期。
# 不包含 Plugin 业务逻辑。
#
# 用法: dcp-ctl {start|stop|restart|status|logs|install|uninstall}
# =============================================================================

set -euo pipefail

PREFIX="${PREFIX:-/opt/dcp}"
PORT="${PORT:-8710}"
IMAGE_TAG="${IMAGE_TAG:-dcp-standalone:latest}"
CONTAINER="dcp-standalone"

usage() {
    echo "用法: dcp-ctl {start|stop|restart|status|logs|install|uninstall}"
    echo ""
    echo "  生命周期:  start    启动服务"
    echo "            stop     停止服务"
    echo "            restart  重启服务"
    echo "  状态查看:  status   查看服务状态（JSON）"
    echo "  日志:      logs     查看容器日志（透传 docker logs 参数）"
    echo "  安装卸载:  install  重新安装容器"
    echo "            uninstall 停止并删除容器（数据目录保留）"
    exit 1
}

case "${1:-}" in
    start)
        if docker ps --filter name="${CONTAINER}" --format '{{.Names}}' | grep -q "${CONTAINER}"; then
            echo "服务已在运行中"
        elif docker ps -a --filter name="${CONTAINER}" --format '{{.Names}}' | grep -q "${CONTAINER}"; then
            echo "启动容器..."
            docker start "${CONTAINER}"
            echo "已启动"
        else
            echo "容器不存在，请执行: dcp-ctl install"
            exit 1
        fi
        ;;
    stop)
        docker stop "${CONTAINER}" 2>/dev/null && echo "已停止" || echo "容器未在运行"
        ;;
    restart)
        docker restart "${CONTAINER}" && echo "已重启" || echo "重启失败"
        ;;
    status)
        if command -v python3 &>/dev/null; then
            curl -s "http://localhost:${PORT}/status" | python3 -m json.tool 2>/dev/null
        else
            curl -s "http://localhost:${PORT}/status"
        fi
        ;;
    logs)
        shift
        docker logs "${@:--n 50}" "${CONTAINER}"
        ;;
    install)
        echo "重新安装容器..."
        docker rm -f "${CONTAINER}" 2>/dev/null || true
        docker run -d \
            --name "${CONTAINER}" \
            --restart unless-stopped \
            -p "${PORT}:${PORT}" \
            -v "${PREFIX}/conf/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro" \
            -v "${PREFIX}/config/plugins:/opt/dcp/config/plugins:ro" \
            -v "${PREFIX}/logs:/opt/dcp/logs" \
            -v /etc/localtime:/etc/localtime:ro \
            "${IMAGE_TAG}"
        sleep 2
        if docker ps --filter name="${CONTAINER}" --format '{{.Names}}' | grep -q "${CONTAINER}"; then
            echo "容器已启动，端口: ${PORT}"
        else
            echo "容器启动失败，查看日志:"
            docker logs "${CONTAINER}" 2>/dev/null || true
        fi
        ;;
    uninstall)
        echo "即将卸载 DCP Standalone"
        echo "  容器将被删除，数据目录 ${PREFIX}/ 保留"
        docker stop "${CONTAINER}" 2>/dev/null || true
        docker rm "${CONTAINER}" 2>/dev/null || true
        echo "已卸载。如需彻底清理: rm -rf ${PREFIX}"
        ;;
    *)
        usage
        ;;
esac
