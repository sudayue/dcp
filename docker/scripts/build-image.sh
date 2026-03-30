#!/usr/bin/env bash
#
# DCP 多架构镜像构建（纯净路径，无 legacy）
# - build-dev              开发镜像（含工具链 + brpc@/usr/local）
# - build-runtime          最小运行镜像
# - build-runtime-debug    运行镜像 + gdb/strace 等
# - export-offline         分别对 amd64/arm64 --load 后 docker save 出离线 tar
# - export-runtime-deps    导出 runtime 构建依赖的基础镜像（ubuntu:22.04、Dockerfile 语法镜像）
# - push-multiarch         可选：多架构推送至仓库（需登录 registry）
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DCP_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

usage() {
    cat <<'EOF'
用法:
  ./build-image.sh <command> [参数...]

命令:
  build-dev [release|debug] [image_tag] [platform]
      默认: release dcp-dev:latest linux/amd64
  build-runtime [release|debug] [image_tag] [platform]
      默认: release dcp-runtime:latest linux/amd64
  build-runtime-debug [release|debug] [image_tag] [platform]
      默认: release dcp-runtime-debug:latest linux/amd64
  export-offline [out_dir] [version_label]
      默认: ./dist/docker-images latest
      生成 6 个 tar: dcp-{dev,runtime,runtime-debug}-{version}-{amd64,arm64}.tar
  export-runtime-deps [out_dir]
      默认: ./docker/offline-images
      导出 Dockerfile.build 中 dcp-runtime/dcp-dev 基底 ubuntu:22.04（amd64/arm64 各一）
      及 BuildKit 语法镜像 docker/dockerfile:1（与 # syntax= 行一致）
  push-multiarch <target> [release|debug] [image_tag] [platforms]
      target: dcp-dev | dcp-runtime | dcp-runtime-debug
      默认 platforms: linux/amd64,linux/arm64

示例:
  ./build-image.sh build-dev release dcp-dev:latest linux/amd64
  ./build-image.sh export-offline ./dist/docker-images v1.0.0
  ./build-image.sh export-runtime-deps ./docker/offline-images
  ./build-image.sh push-multiarch dcp-runtime release registry.example.com/dcp/runtime:latest
EOF
}

# 离线「重新构建」runtime/dev 镜像时所需的基础层：与 Dockerfile.build 中 FROM ubuntu:22.04 及 # syntax= 一致。
# 仅运行已 docker save 的 dcp-runtime 成品 tar 时一般不需要单独导入 base（成品已含完整层）。
cmd_export_runtime_deps() {
    local out_dir="${1:-${DCP_ROOT}/docker/offline-images}"
    mkdir -p "${out_dir}"

    echo "=== export-runtime-deps: ubuntu:22.04 (linux/amd64, linux/arm64) -> ${out_dir} ==="
    for arch in amd64 arm64; do
        echo "=== pull ubuntu:22.04 platform=linux/${arch} ==="
        docker pull --platform "linux/${arch}" ubuntu:22.04
        echo "=== docker save -> ${out_dir}/base-ubuntu-22.04-${arch}.tar ==="
        docker save ubuntu:22.04 -o "${out_dir}/base-ubuntu-22.04-${arch}.tar"
        docker rmi -f ubuntu:22.04 2>/dev/null || true
    done

    echo "=== export-runtime-deps: docker/dockerfile:1 (BuildKit Dockerfile frontend) ==="
    docker pull docker/dockerfile:1
    echo "=== docker save -> ${out_dir}/base-dockerfile-frontend-1.tar ==="
    docker save docker/dockerfile:1 -o "${out_dir}/base-dockerfile-frontend-1.tar"

    echo "=== Done. Load order on offline build host: base-*.tar first, then build. ==="
}

# 确保存在名为 dcp-multiarch 的 buildx 构建器并设为当前使用；多架构/交叉构建依赖此实例。
ensure_buildx_builder() {
    if ! docker buildx inspect dcp-multiarch >/dev/null 2>&1; then
        echo "=== Creating buildx builder: dcp-multiarch ==="
        docker buildx create --name dcp-multiarch --use >/dev/null
    else
        docker buildx use dcp-multiarch
    fi
    docker buildx inspect --bootstrap >/dev/null
}

# 将脚本中的镜像种类（dev|runtime|runtime-debug）映射为 Dockerfile.build 的 --target 名称。
dockerfile_target_for() {
    case "$1" in
        dev) echo "dcp-dev" ;;
        runtime) echo "dcp-runtime" ;;
        runtime-debug) echo "dcp-runtime-debug" ;;
        *)
            echo "unknown image kind: $1" >&2
            exit 1
            ;;
    esac
}

# 在指定单平台上构建并 --load 到本机 Docker（一次一个 platform）；用于 build-dev / build-runtime / build-runtime-debug。
build_one() {
    local kind="$1"
    local build_variant="$2"
    local image_tag="$3"
    local platform="$4"
    local target
    target="$(dockerfile_target_for "${kind}")"
    cd "${DCP_ROOT}"
    ensure_buildx_builder
    echo "=== buildx --load: target=${target} platform=${platform} tag=${image_tag} ==="
    docker buildx build \
        -f docker/Dockerfile.build \
        --target "${target}" \
        --platform "${platform}" \
        --build-arg "BUILD_MODE=${build_variant}" \
        -t "${image_tag}" \
        --load \
        .
}

# 以下为各子命令入口：解析默认参数后调用 build_one 或专用逻辑。

cmd_build_dev() {
    local bv="${1:-release}"
    local tag="${2:-dcp-dev:latest}"
    local plat="${3:-linux/amd64}"
    bv="$(echo "${bv}" | tr '[:upper:]' '[:lower:]')"
    build_one "dev" "${bv}" "${tag}" "${plat}"
}

cmd_build_runtime() {
    local bv="${1:-release}"
    local tag="${2:-dcp-runtime:latest}"
    local plat="${3:-linux/amd64}"
    bv="$(echo "${bv}" | tr '[:upper:]' '[:lower:]')"
    build_one "runtime" "${bv}" "${tag}" "${plat}"
}

cmd_build_runtime_debug() {
    local bv="${1:-release}"
    local tag="${2:-dcp-runtime-debug:latest}"
    local plat="${3:-linux/amd64}"
    bv="$(echo "${bv}" | tr '[:upper:]' '[:lower:]')"
    build_one "runtime-debug" "${bv}" "${tag}" "${plat}"
}

# 离线交付：对 amd64/arm64 各构建三种镜像（dev/runtime/runtime-debug），共 6 个 tar。
# 每轮 build --load 后 docker save；BUILD_MODE 固定 release。
cmd_export_offline() {
    local out_dir="${1:-${DCP_ROOT}/dist/docker-images}"
    local ver="${2:-latest}"
    mkdir -p "${out_dir}"
    cd "${DCP_ROOT}"
    ensure_buildx_builder

    for arch in amd64 arm64; do
        local plat="linux/${arch}"
        for kind in dev runtime runtime-debug; do
            local target
            target="$(dockerfile_target_for "${kind}")"
            local tag="dcp-${kind}:export-${ver}-${arch}"
            echo "=== export-offline: ${target} ${plat} -> ${tag} ==="
            docker buildx build \
                -f docker/Dockerfile.build \
                --target "${target}" \
                --platform "${plat}" \
                --build-arg BUILD_MODE=release \
                -t "${tag}" \
                --load \
                .
            local tar_name="dcp-${kind}-${ver}-${arch}.tar"
            echo "=== docker save -> ${out_dir}/${tar_name} ==="
            docker save "${tag}" -o "${out_dir}/${tar_name}"
        done
    done
    echo "=== Done. Load with: docker load -i <file>.tar ==="
}

# 构建并推送多架构 manifest 到 registry（需 docker login）；使用 --push，不在本机加载镜像。
cmd_push_multiarch() {
    local kind="${1:?need target: dev|runtime|runtime-debug}"
    local bv="${2:-release}"
    local tag="${3:?need image tag e.g. registry/namespace/dcp-runtime:latest}"
    local platforms="${4:-linux/amd64,linux/arm64}"
    bv="$(echo "${bv}" | tr '[:upper:]' '[:lower:]')"
    local target
    case "${kind}" in
        dev) target="dcp-dev" ;;
        runtime) target="dcp-runtime" ;;
        runtime-debug) target="dcp-runtime-debug" ;;
        *)
            echo "target must be dev, runtime, or runtime-debug" >&2
            exit 1
            ;;
    esac
    cd "${DCP_ROOT}"
    ensure_buildx_builder
    echo "=== buildx --push: target=${target} platforms=${platforms} tag=${tag} ==="
    docker buildx build \
        -f docker/Dockerfile.build \
        --target "${target}" \
        --platform "${platforms}" \
        --build-arg "BUILD_MODE=${bv}" \
        -t "${tag}" \
        --push \
        .
}

# 主流程：子命令名大小写不敏感，第一个参数为 COMMAND，其余透传给对应 cmd_*。
COMMAND="${1:-}"
if [[ -z "${COMMAND}" ]]; then
    usage
    exit 1
fi
COMMAND="$(echo "${COMMAND}" | tr '[:upper:]' '[:lower:]')"
shift || true

case "${COMMAND}" in
    build-dev)
        cmd_build_dev "$@"
        ;;
    build-runtime)
        cmd_build_runtime "$@"
        ;;
    build-runtime-debug)
        cmd_build_runtime_debug "$@"
        ;;
    export-offline)
        cmd_export_offline "$@"
        ;;
    export-runtime-deps)
        cmd_export_runtime_deps "$@"
        ;;
    push-multiarch)
        cmd_push_multiarch "$@"
        ;;
    -h|--help|help)
        usage
        ;;
    *)
        echo "Unknown command: ${COMMAND}" >&2
        usage
        exit 1
        ;;
esac

echo ""
echo "OK: ${COMMAND} completed."
