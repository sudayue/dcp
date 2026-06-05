#!/usr/bin/env bash
# dcp-diag-so.sh — 对 .so 文件做 ISA 兼容性审计
#
# 用法:
#   bin/dcp-diag-so.sh <path/to/lib.so>
#   bin/dcp-diag-so.sh --cpu-only          # 仅显示当前 CPU 支持的指令集
#
# 诊断维度:
#   1. ELF 头 (class, machine, entry)
#   2. .so 中实际使用的 SIMD 指令集
#   3. 当前 CPU 支持的指令集
#   4. 综合兼容性结论
#
# 常见问题:
#   - SIGILL on dlopen: 通常是因为 .so 包含 AVX512 指令但 CPU 不支持
#   - 编译机器与部署机器 CPU 代际不同 (如 Xeon E5 vs Xeon Gold)
set -euo pipefail

# ---------- 颜色 ----------
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[0;33m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color

# ---------- CPU flags 读取 ----------
get_cpu_flags() {
    if [[ -r /proc/cpuinfo ]]; then
        grep -m1 '^flags' /proc/cpuinfo | sed 's/^flags\s*:\s*//'
    elif command -v sysctl &>/dev/null && sysctl -n machdep.cpu.features &>/dev/null 2>&1; then
        # macOS fallback
        sysctl -n machdep.cpu.features | tr '[:upper:]' '[:lower:]'
    else
        echo "(unable to detect CPU flags)"
    fi
}

# ---------- ELF 头 ----------
show_elf_header() {
    local so="$1"
    if ! command -v readelf &>/dev/null; then
        echo -e "${YELLOW}[WARN] readelf not found, skipping ELF header${NC}"
        return
    fi

    echo -e "${CYAN}=== ELF Header ===${NC}"
    readelf -h "$so" | grep -E 'Class:|OS/ABI:|Machine:|Entry point address:' | sed 's/^  //'
    echo ""

    local machine
    machine=$(readelf -h "$so" | grep 'Machine:' | awk '{print $NF}')
    local host_arch
    host_arch=$(uname -m)

    # readelf 输出格式: "Advanced Micro Devices X86-64" → awk '{print $NF}' → "X86-64"
    case "$machine" in
        X86-64|AMD_x86-64|Advanced*) machine_name="x86_64" ;;
        AArch64)                      machine_name="aarch64" ;;
        *)                            machine_name="$machine" ;;
    esac

    if [[ "$host_arch" == "x86_64" && "$machine_name" != "x86_64" ]]; then
        echo -e "${RED}[FATAL] Architecture mismatch: host=$(uname -m), .so=$machine_name${NC}"
        echo ""
    elif [[ "$host_arch" == "aarch64" && "$machine_name" != "aarch64" ]]; then
        echo -e "${RED}[FATAL] Architecture mismatch: host=$(uname -m), .so=$machine_name${NC}"
        echo ""
    else
        echo -e "${GREEN}[OK] Architecture matches: host=$host_arch, .so=$machine_name${NC}"
        echo ""
    fi

    # ELF class
    local elf_class
    elf_class=$(readelf -h "$so" | grep 'Class:' | awk '{print $NF}')
    case "$elf_class" in
        ELF64) echo -e "${GREEN}[OK] ELF class: 64-bit${NC}" ;;
        ELF32) echo -e "${YELLOW}[WARN] ELF class: 32-bit (on 64-bit host?)${NC}" ;;
        *) echo -e "${YELLOW}[WARN] Unexpected ELF class: $elf_class${NC}" ;;
    esac
    echo ""
}

# ---------- ISA 指令集检测 ----------
# 按指令集分组扫描 objdump 输出，统计各扩展的使用情况
detect_isa_usage() {
    local so="$1"
    if ! command -v objdump &>/dev/null; then
        echo -e "${YELLOW}[WARN] objdump not found, skipping ISA detection${NC}"
        return
    fi

    echo -e "${CYAN}=== ISA Extension Usage (from .text disassembly) ===${NC}"

    # 定义检测模式（正则 → ISA 扩展名）
    declare -A PATTERNS=(
        ["vaes"]="AES-NI"
        ["vpclmul"]="PCLMUL"
        ["vfmadd[123]"]="FMA"
        ["vfmsub[123]"]="FMA"
        ["vfnmadd[123]"]="FMA"
        ["vfmsub[123]"]="FMA"
        ["vpbroadcast[bwdq]"]="AVX2"
        ["vpermd"]="AVX2"
        ["vpermq"]="AVX2"
        ["vpgather"]="AVX2"
        ["vpsllv[dq]"]="AVX2"
        ["vpsrav[dq]"]="AVX2"
        ["vpsrlv[dq]"]="AVX2"
        ["vpmaskmov[dq]"]="AVX2"
        ["vbroadcastss"]="AVX2"
        ["vbroadcastsd"]="AVX2"
        ["vinserti128"]="AVX2"
        ["vextracti128"]="AVX2"
        ["vperm2i128"]="AVX2"
        ["vpmins[bwd]"]="AVX2"
        ["vpmaxs[bwd]"]="AVX2"
        ["vpmaddubsw"]="AVX2"
        ["vzeroupper"]="AVX"
        ["vxorps"]="AVX"
        ["vmovaps"]="AVX"
        ["vmovups"]="AVX"
        ["vmovdqa"]="AVX"
        ["vmovdqu"]="AVX"
        ["vaddps"]="AVX"
        ["vmulps"]="AVX"
        ["vsubps"]="AVX"
        ["vdivps"]="AVX"
        ["vsqrtps"]="AVX"
        ["vminps"]="AVX"
        ["vmaxps"]="AVX"
        ["vcvttss2si"]="AVX"
        ["vroundps"]="AVX"
        ["vandps"]="AVX"
        ["vorps"]="AVX"
        ["vblendvps"]="AVX"
        ["vshufps"]="AVX"
        ["vunpcklps"]="AVX"
        ["vunpckhps"]="AVX"
        ["vinsertps"]="AVX"
        ["vmaskmovps"]="AVX"
        ["vpermilps"]="AVX"
        ["vpermilpd"]="AVX"
        ["vcvtdq2ps"]="AVX"
        ["vcvtps2dq"]="AVX"
        ["vcvttpd2dq"]="AVX"
        ["vcvtpd2ps"]="AVX"
        ["vcvtps2pd"]="AVX"
        ["vhaddps"]="AVX"
        ["vhsubps"]="AVX"
        ["vdp"]="AVX"
        ["vrcpps"]="AVX"
        ["vrsqrtps"]="AVX"
        ["vbroadcastf128"]="AVX"
        ["vextractf128"]="AVX"
        ["vinsertf128"]="AVX"
        ["vcmpps"]="AVX"
        ["vcomiss"]="AVX"
        ["vucomiss"]="AVX"
        ["vmovss"]="AVX"
        ["vmovsd"]="AVX"
        ["vmovhlps"]="AVX"
        ["vmovlhps"]="AVX"
        ["vmovmskps"]="AVX"
        ["vmovmskpd"]="AVX"
        ["vlddqu"]="AVX"
        ["vmaskmovdqu"]="AVX"
        ["vptest"]="AVX"
        ["vcvtsi2ss"]="AVX"
        ["vcvtsi2sd"]="AVX"
        ["vcvtsd2si"]="AVX"
        ["vcvttsd2si"]="AVX"
        ["vcvtss2sd"]="AVX"
        ["vcvtsd2ss"]="AVX"
        ["vcvtph2ps"]="AVX"
        ["vcvtps2ph"]="AVX"
        ["vbroadcastf64x2"]="AVX-512"
        ["vbroadcasti64x2"]="AVX-512"
        ["vbroadcastf32x4"]="AVX-512"
        ["vbroadcasti32x4"]="AVX-512"
        ["vbroadcastf32x8"]="AVX-512"
        ["vbroadcasti32x8"]="AVX-512"
        ["vbroadcastf64x4"]="AVX-512"
        ["vbroadcasti64x4"]="AVX-512"
        ["vperm[bdqw][[:space:]]"]="AVX-512"
        ["vpermi2[bpdq][[:space:]]"]="AVX-512"
        ["vpermt2[bpdq][[:space:]]"]="AVX-512"
        ["vpgather[dq][dqp][[:space:]]"]="AVX-512"
        ["vpscatter[dq][dqp][[:space:]]"]="AVX-512"
        ["vscatter[dq]p[ds]"]="AVX-512"
        ["vgather[dq]p[ds]"]="AVX-512"
        ["vcompress[bps][dsw]"]="AVX-512"
        ["vexpand[bps][dsw]"]="AVX-512"
        ["vdbpsadbw"]="AVX-512"
        ["vfmadd.*\{"]="AVX-512"
        ["vpconflict[dq]"]="AVX-512"
        ["vplzcnt[dq]"]="AVX-512"
        ["vpexpand[dq]"]="AVX-512"
        ["vpopcnt[bwdq]"]="AVX-512"
        ["vrndscale"]="AVX-512"
        ["vreduce"]="AVX-512"
        ["vrangep[ds]"]="AVX-512"
        ["vgetexp[ps][ds]"]="AVX-512"
        ["vgetmant[ps][ds]"]="AVX-512"
        ["vfixupimm[ps][ds]"]="AVX-512"
        ["vscalef[ps][ds]"]="AVX-512"
        ["vrcp14[ps][ds]"]="AVX-512"
        ["vrsqrt14[ps][ds]"]="AVX-512"
        ["vpmov"]="AVX-512"
        ["vpcmp"]="AVX-512"
        ["vpadd[bdqw][[:space:]]"]="AVX-512"
        ["vpsub"]="AVX-512"
        ["vpmull"]="AVX-512"
        ["vpcmp[bdqw][[:space:]]"]="AVX-512"
        ["kmov[bdqw]"]="AVX-512"
        ["kortest"]="AVX-512"
        ["kand"]="AVX-512"
        ["kor"]="AVX-512"
        ["kxor"]="AVX-512"
        ["knot"]="AVX-512"
        ["kadd"]="AVX-512"
        ["kshift"]="AVX-512"
        ["kunpck"]="AVX-512"
        ["vptestnm"]="AVX-512"
        ["vpcmpuq"]="AVX-512"
        ["vpcmpd"]="AVX-512"
        ["vshuff32x4"]="AVX-512"
        ["vshuff64x2"]="AVX-512"
        ["vshufi32x4"]="AVX-512"
        ["vshufi64x2"]="AVX-512"
        ["valign[dq]"]="AVX-512"
        ["vinserti32x4"]="AVX-512"
        ["vinserti64x2"]="AVX-512"
        ["vextracti32x4"]="AVX-512"
        ["vextracti64x2"]="AVX-512"
        ["vinsertf32x4"]="AVX-512"
        ["vinsertf64x2"]="AVX-512"
        ["vextractf32x4"]="AVX-512"
        ["vextractf64x2"]="AVX-512"
        ["vpternlog[dq]"]="AVX-512"
        ["vpmadd52"]="AVX-512-IFMA"
        ["vpdpbusd"]="AVX-512-VNNI"
        ["vpdpwssd"]="AVX-512-VNNI"
        ["vdpbf16ps"]="AVX-512-BF16"
        ["vcvtne2ps2bf16"]="AVX-512-BF16"
        ["vp2intersect"]="AVX-512-VP2INTERSECT"
        ["vpshufbitqmb"]="AVX-512-BITALG"
        ["vpopcnt[bwdq]"]="AVX-512-BITALG"
        ["gf2p8affineqb"]="GFNI"
        ["gf2p8mulb"]="GFNI"
        ["vaesdec"]="VAES"
        ["vaesenc"]="VAES"
        ["vpclmulqdq"]="VPCLMULQDQ"
    )

    # 临时文件存 objdump 输出
    local dumpfile
    dumpfile=$(mktemp)
    trap "rm -f $dumpfile" EXIT

    objdump -d "$so" > "$dumpfile" 2>/dev/null || {
        echo -e "${YELLOW}[WARN] objdump failed on $so${NC}"
        return
    }

    # 统计各 ISA 扩展
    declare -A isa_counts
    local total_insns=0

    for pattern in "${!PATTERNS[@]}"; do
        local isa="${PATTERNS[$pattern]}"
        local count
        count=$(grep -cIE "[[:space:]]${pattern}[[:space:]]" "$dumpfile" 2>/dev/null || true)
        if [[ "$count" -gt 0 ]]; then
            isa_counts[$isa]=$(( ${isa_counts[$isa]:-0} + count ))
            total_insns=$((total_insns + count))
        fi
    done

    if [[ $total_insns -eq 0 ]]; then
        echo "  No vector/SIMD instructions detected (or objdump parsing failed)"
        echo ""
        return
    fi

    # 输出各 ISA 扩展统计（按优先级排序）
    local priority_isas=("AVX-512-BF16" "AVX-512-VNNI" "AVX-512-IFMA" "AVX-512-BITALG"
                         "AVX-512-VP2INTERSECT" "AVX-512" "GFNI" "VAES" "VPCLMULQDQ"
                         "AVX2" "FMA" "AVX" "AES-NI" "PCLMUL")

    for isa in "${priority_isas[@]}"; do
        local count="${isa_counts[$isa]:-0}"
        if [[ "$count" -gt 0 ]]; then
            printf "  %-20s %5d instructions\n" "${isa}:" "$count"
        fi
    done
    echo "  -----------------------------------"
    printf "  %-20s %5d instructions\n" "TOTAL (vector):" "$total_insns"
    echo ""
}

# ---------- 兼容性对比 ----------
check_compatibility() {
    local so="$1"
    local cpu_flags="$2"

    echo -e "${CYAN}=== Compatibility Check ===${NC}"

    # 提取 CPU 支持的指令集
    local cpu_has_avx2=false
    local cpu_has_avx=false
    local cpu_has_avx512f=false
    local cpu_has_fma=false
    local cpu_has_sse4_2=false

    for flag in $cpu_flags; do
        case "$flag" in
            avx2) cpu_has_avx2=true ;;
            avx) cpu_has_avx=true ;;
            avx512f) cpu_has_avx512f=true ;;
            fma) cpu_has_fma=true ;;
            sse4_2) cpu_has_sse4_2=true ;;
        esac
    done

    echo "  CPU supports:"
    printf "    SSE4.2 : %s\n" "$($cpu_has_sse4_2 && echo -e "${GREEN}YES${NC}" || echo -e "${RED}NO${NC}")"
    printf "    AVX    : %s\n" "$($cpu_has_avx && echo -e "${GREEN}YES${NC}" || echo -e "${RED}NO${NC}")"
    printf "    AVX2   : %s\n" "$($cpu_has_avx2 && echo -e "${GREEN}YES${NC}" || echo -e "${RED}NO${NC}")"
    printf "    FMA    : %s\n" "$($cpu_has_fma && echo -e "${GREEN}YES${NC}" || echo -e "${RED}NO${NC}")"
    printf "    AVX512F: %s\n" "$($cpu_has_avx512f && echo -e "${GREEN}YES${NC}" || echo -e "${RED}NO${NC}")"
    echo ""

    # 检测 .so 需要的 ISA 级别
    if ! command -v objdump &>/dev/null; then
        echo -e "${YELLOW}[WARN] Cannot check ISA compatibility (objdump not found)${NC}"
        return
    fi

    local dumpfile
    dumpfile=$(mktemp)
    trap "rm -f $dumpfile" EXIT
    objdump -d "$so" > "$dumpfile" 2>/dev/null || return

    # AVX-512 检测优先级最高
    local has_512
    has_512=$(grep -cIE '[[:space:]](vperm[bdqw][[:space:]]|vpermi2|vpermt2|vpgather[dq][dqp][[:space:]]|vpscatter|vbroadcast[if].*[xyz].*[248]|kadd|kortest|kmov|vpcmp[bqud]|vcompress|vexpand|vpconflict|vplzcnt|vpexpand|vpopcnt[bdwq]|vrndscale|vreduce|vrangep|vgetexp|vgetmant|vfixupimm|vscalef|vrcp14|vrsqrt14|vpmov|vpternlog|vshuff32x4|vshuff64x2|vshufi32x4|vshufi64x2|valign|vinserti32x4|vextracti32x4|vdbpsadbw|vpdpbusd|vpdpwssd|vdpbf16ps|vcvtne2ps2bf16|vp2intersect|vpshufbitqmb|vpmadd52)[[:space:]]' "$dumpfile" 2>/dev/null || true)

    local has_avx2
    has_avx2=$(grep -cIE '[[:space:]](vpbroadcast[bwdq]|vpermd|vpermq|vpgather[qd][qd]|vpsllv[dq]|vpsrav[dq]|vpsrlv[dq]|vpmaskmov[dq])[[:space:]]' "$dumpfile" 2>/dev/null || true)

    if [[ "$has_512" -gt 0 ]]; then
        echo -e "${RED}[FATAL] .so requires AVX-512 ($has_512 instructions), but CPU $($cpu_has_avx512f && echo 'supports' || echo 'does NOT support') AVX-512F${NC}"
        echo "  → Loading this .so will trigger SIGILL!"
        echo "  → Recompile with: -march=x86-64-v3 (AVX2 max) or -march=x86-64-v2 (SSE4.2 max)"
        echo ""
    elif [[ "$has_avx2" -gt 0 && "$cpu_has_avx2" == false ]]; then
        echo -e "${RED}[FATAL] .so requires AVX2 ($has_avx2 instructions), but CPU does NOT support AVX2${NC}"
        echo "  → Loading this .so will trigger SIGILL!"
        echo "  → Recompile with: -march=x86-64-v2"
        echo ""
    else
        echo -e "${GREEN}[OK] No obvious ISA incompatibility detected${NC}"
        if [[ "$has_avx2" -gt 0 ]]; then
            echo "  Note: .so uses AVX2 ($has_avx2 instructions), CPU supports AVX2"
        fi
        if [[ "$has_512" -gt 0 ]]; then
            echo "  Note: .so uses AVX-512 ($has_512 instructions), CPU supports AVX-512F"
        fi
        echo "  If SIGILL still occurs, check for:"
        echo "    - Missing CPU feature: compare 'flags' line vs ISA usage above"
        echo "    - Corrupted .so: md5sum $so"
        echo "    - IFUNC dispatch pointing to wrong implementation"
        echo ""
    fi
}

# ---------- 主入口 ----------
main() {
    if [[ $# -lt 1 ]]; then
        echo "用法: $0 <path/to/lib.so>"
        echo "      $0 --cpu-only     # 仅显示当前 CPU 指令集"
        exit 1
    fi

    if [[ "$1" == "--cpu-only" ]]; then
        echo -e "${CYAN}=== CPU Flags ===${NC}"
        get_cpu_flags
        exit 0
    fi

    local so="$1"

    if [[ ! -f "$so" ]]; then
        echo -e "${RED}Error: file not found: $so${NC}"
        exit 1
    fi

    echo -e "${CYAN}==========================================================${NC}"
    echo -e "${CYAN}  DCP Shared Library ISA Compatibility Report${NC}"
    echo -e "${CYAN}  Target: $(realpath "$so")${NC}"
    echo -e "${CYAN}==========================================================${NC}"
    echo ""

    show_elf_header "$so"
    detect_isa_usage "$so"

    local cpu_flags
    cpu_flags=$(get_cpu_flags)
    echo -e "${CYAN}=== Current CPU Flags ===${NC}"
    echo "  $cpu_flags"
    echo ""

    check_compatibility "$so" "$cpu_flags"
}

main "$@"
