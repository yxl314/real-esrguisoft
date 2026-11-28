#!/usr/bin/env bash
# ============================================================================
# 下载多引擎（RIFE / Real-CUGAN / waifu2x / RealSR）到 bin/<family>/
#
# 本项目除 Real-ESRGAN（已随仓库入库）外，其余引擎体积大、不入库，由本脚本
# 按需下载到 bin/<family>/：
#
#   bin/rife/       rife-ncnn-vulkan          rife-v4.6/ ...
#   bin/realcugan/  realcugan-ncnn-vulkan     models-se/ models-pro/ ...
#   bin/waifu2x/    waifu2x-ncnn-vulkan       models-cunet/ ...
#   bin/realsr/     realsr-ncnn-vulkan        models-DF2K/ ...
#
# 行为约定：
#   - 幂等：目标布局（可执行文件 + 关键模型权重）完整时跳过；--force 强制重装
#     （目标是符号链接时拒绝覆盖）。
#   - 通过 GitHub API 解析 release 资产名（不硬编码版本号）；--tag 可锁定版本；
#     GITHUB_TOKEN 可缓解 API 限流。
#   - 下载后解压到临时目录，复制“可执行文件所在目录”的全部内容，再做布局校验；
#     失败时列出缺失文件。
#   - 离线 / 镜像：
#       RESR_ENGINE_ARCHIVE_DIR  本地压缩包目录（设置后不联网，直接解压安装）
#       RESR_ENGINE_MIRROR       下载 URL 前缀（例如 https://ghproxy.com/）
#   - 不下载 realesrgan（已入库）。
#
# 用法: tools/fetch-engines.sh [选项]
#   -d, --destination <dir> 目标 bin 目录（默认 <仓库根>/bin）
#   -e, --engine <name>     只装指定引擎，可重复（默认全部四个）
#   -t, --tag <tag>         Release tag（默认 latest）
#   -f, --force             布局完整也重新下载安装
#       --check-only        只检查已安装布局（不联网、不写文件），有缺失退出码 1
#   -h, --help              显示帮助
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

DESTINATION="${REPO_ROOT}/bin"
TAG="latest"
FORCE=0
CHECK_ONLY=0
ENGINES=()

usage() {
    sed -n '2,40p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        -d|--destination)
            [ $# -ge 2 ] || { echo "错误: $1 缺少参数" >&2; exit 2; }
            DESTINATION="$2"
            shift 2
            ;;
        -e|--engine)
            [ $# -ge 2 ] || { echo "错误: $1 缺少参数" >&2; exit 2; }
            ENGINES+=("$2")
            shift 2
            ;;
        -t|--tag)
            [ $# -ge 2 ] || { echo "错误: $1 缺少参数" >&2; exit 2; }
            TAG="$2"
            shift 2
            ;;
        -f|--force)
            FORCE=1
            shift
            ;;
        --check-only)
            CHECK_ONLY=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "错误: 未知参数 '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

DEFAULT_ENGINES=(rife realcugan waifu2x realsr)
if [ ${#ENGINES[@]} -eq 0 ]; then
    ENGINES=("${DEFAULT_ENGINES[@]}")
fi

# 按宿主平台选择 release 资产与可执行文件名
case "$(uname -s)" in
    Linux*) ASSET_PLATFORM="ubuntu"; EXE_SUFFIX="" ;;
    Darwin*) ASSET_PLATFORM="macos"; EXE_SUFFIX="" ;;
    MINGW*|MSYS*|CYGWIN*) ASSET_PLATFORM="windows"; EXE_SUFFIX=".exe" ;;
    *)
        echo "错误: 不支持的平台 $(uname -s)" >&2
        exit 2
        ;;
esac

# 引擎仓库地址（GitHub）
engine_repo() {
    case "$1" in
        rife) echo "nihui/rife-ncnn-vulkan" ;;
        realcugan) echo "nihui/realcugan-ncnn-vulkan" ;;
        waifu2x) echo "nihui/waifu2x-ncnn-vulkan" ;;
        realsr) echo "nihui/realsr-ncnn-vulkan" ;;
        *) return 1 ;;
    esac
}

# 布局校验清单（相对 bin/<family>/；可执行文件 + 应用实际用到的默认模型权重）
engine_required_files() {
    case "$1" in
        rife)
            printf '%s\n' \
                "rife-ncnn-vulkan${EXE_SUFFIX}" \
                "rife-v4.6/flownet.param" \
                "rife-v4.6/flownet.bin"
            ;;
        realcugan)
            printf '%s\n' \
                "realcugan-ncnn-vulkan${EXE_SUFFIX}" \
                "models-se/up2x-no-denoise.param" \
                "models-se/up2x-no-denoise.bin" \
                "models-pro/up2x-no-denoise.param" \
                "models-pro/up2x-no-denoise.bin"
            ;;
        waifu2x)
            printf '%s\n' \
                "waifu2x-ncnn-vulkan${EXE_SUFFIX}" \
                "models-cunet/noise0_scale2.0x_model.param" \
                "models-cunet/noise0_scale2.0x_model.bin"
            ;;
        realsr)
            printf '%s\n' \
                "realsr-ncnn-vulkan${EXE_SUFFIX}" \
                "models-DF2K/x4.param" \
                "models-DF2K/x4.bin"
            ;;
        *) return 1 ;;
    esac
}

# 输出布局中缺失的相对路径（每行一个；无输出 = 布局完整）
missing_layout_files() {
    local root="$1"
    shift
    local relative
    for relative in "$@"; do
        if [ ! -f "${root}/${relative}" ]; then
            printf '%s\n' "${relative}"
        fi
    done
}

# 通过 GitHub API 找到匹配资产名的下载地址
resolve_asset_url() {
    local repo="$1"
    local release_tag="$2"
    local asset_regex="$3"
    local api_url
    if [ "${release_tag}" = "latest" ]; then
        api_url="https://api.github.com/repos/${repo}/releases/latest"
    else
        api_url="https://api.github.com/repos/${repo}/releases/tags/${release_tag}"
    fi

    local curl_args=(-fsSL --retry 3
        -H 'User-Agent: resr-fetch-engines'
        -H 'Accept: application/vnd.github+json')
    if [ -n "${GITHUB_TOKEN:-}" ]; then
        curl_args+=(-H "Authorization: Bearer ${GITHUB_TOKEN}")
    fi

    echo "  查询 release: ${api_url}" >&2
    local json
    if ! json="$(curl "${curl_args[@]}" "${api_url}")"; then
        echo "错误: 查询 GitHub release 失败（网络/代理/限流？可设置 GITHUB_TOKEN）" >&2
        return 1
    fi

    local url
    url="$(printf '%s' "${json}" \
        | grep -o '"browser_download_url"[[:space:]]*:[[:space:]]*"[^"]*"' \
        | sed 's/^[^:]*:[[:space:]]*"//; s/"$//' \
        | grep -E "${asset_regex}" \
        | head -n 1 || true)"
    if [ -z "${url}" ]; then
        echo "错误: release 中没有匹配 '${asset_regex}' 的资产；可用资产:" >&2
        printf '%s' "${json}" \
            | grep -o '"name"[[:space:]]*:[[:space:]]*"[^"]*"' \
            | sed 's/^[^:]*:[[:space:]]*"//; s/"$//' >&2
        return 1
    fi
    printf '%s' "${url}"
}

# 单个引擎的安装流程
install_engine() {
    local name="$1"
    local target="$2"
    local work_dir="$3"
    local repo
    repo="$(engine_repo "${name}")"
    local asset_regex="^${name}-ncnn-vulkan-.+-${ASSET_PLATFORM}\\.zip$"
    local zip_path="${work_dir}/${name}.zip"
    local staging="${work_dir}/${name}-extract"

    # 1) 取压缩包：优先本地离线目录，否则解析 GitHub release 并下载
    if [ -n "${RESR_ENGINE_ARCHIVE_DIR:-}" ]; then
        if [ ! -d "${RESR_ENGINE_ARCHIVE_DIR}" ]; then
            echo "错误: RESR_ENGINE_ARCHIVE_DIR 不是目录: ${RESR_ENGINE_ARCHIVE_DIR}" >&2
            return 1
        fi
        local local_archive
        local_archive="$(find "${RESR_ENGINE_ARCHIVE_DIR}" -maxdepth 1 -type f \
            -name '*.zip' | sort | while read -r candidate; do
                if printf '%s' "$(basename "${candidate}")" | grep -qE "${asset_regex}"; then
                    printf '%s' "${candidate}"
                    break
                fi
            done)"
        if [ -z "${local_archive}" ]; then
            echo "错误: 本地压缩包目录中没有匹配 '${asset_regex}' 的文件: ${RESR_ENGINE_ARCHIVE_DIR}" >&2
            return 1
        fi
        echo "  使用本地压缩包: ${local_archive}"
        cp -f "${local_archive}" "${zip_path}"
    else
        local url
        if ! url="$(resolve_asset_url "${repo}" "${TAG}" "${asset_regex}")"; then
            return 1
        fi
        if [ -n "${RESR_ENGINE_MIRROR:-}" ]; then
            url="${RESR_ENGINE_MIRROR%/}/${url}"
        fi
        echo "  下载: ${url}"
        if ! curl -fL --retry 3 -o "${zip_path}" "${url}"; then
            echo "错误: 下载失败: ${url}" >&2
            return 1
        fi
    fi

    # 2) 解压到临时目录并定位“可执行文件所在目录”（zip 通常带一层版本目录）
    local exe_name
    exe_name="$(engine_required_files "${name}" | head -n 1)"
    if ! command -v unzip >/dev/null 2>&1; then
        echo "错误: 需要 unzip 才能解压引擎包（Debian/Ubuntu: apt install unzip）" >&2
        return 1
    fi
    unzip -q "${zip_path}" -d "${staging}"
    local executable
    executable="$(find "${staging}" -type f -name "${exe_name}" -print -quit)"
    if [ -z "${executable}" ]; then
        echo "错误: 压缩包布局异常：未找到 ${exe_name}" >&2
        return 1
    fi
    local payload_dir
    payload_dir="$(dirname "${executable}")"

    # 3) 复制到目标目录并做布局校验（目标为符号链接时拒绝覆盖）
    if [ -L "${target}" ]; then
        echo "错误: ${target} 是符号链接，拒绝覆盖。请手动删除链接（保留真实目录）后重试" >&2
        return 1
    fi
    mkdir -p "${target}"
    cp -a "${payload_dir}/." "${target}/"

    local missing
    missing="$(missing_layout_files "${target}" $(engine_required_files "${name}"))"
    if [ -n "${missing}" ]; then
        echo "错误: 安装后布局校验失败，缺少:" >&2
        printf '  %s\n' ${missing} >&2
        return 1
    fi
    echo "  已安装 ${name} -> ${target}"
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
FAILURES=()
REQUESTED=()

for name in "${ENGINES[@]}"; do
    if [ "${name}" = "realesrgan" ]; then
        FAILURES+=("realesrgan 已随仓库入库（bin/realesrgan），无需下载")
        continue
    fi
    if ! engine_repo "${name}" >/dev/null 2>&1; then
        FAILURES+=("未知引擎 '${name}'（支持: ${DEFAULT_ENGINES[*]}）")
        continue
    fi
    REQUESTED+=("${name}")
done

echo "引擎安装目标: ${DESTINATION}"
WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/resr-fetch-engines-XXXXXX")"
trap 'rm -rf "${WORK_DIR}"' EXIT

for name in "${REQUESTED[@]}"; do
    target="${DESTINATION}/${name}"
    echo "[${name}] ${target}"

    mapfile -t required < <(engine_required_files "${name}")
    missing=()
    if [ -d "${target}" ]; then
        mapfile -t missing < <(missing_layout_files "${target}" "${required[@]}")
    else
        missing=("${required[@]}")
    fi

    if [ ${#missing[@]} -eq 0 ] && [ "${FORCE}" -eq 0 ]; then
        echo "  布局已完整，跳过（如需重装: --force）"
        continue
    fi
    if [ "${CHECK_ONLY}" -eq 1 ]; then
        if [ ${#missing[@]} -gt 0 ]; then
            FAILURES+=("${name} -> ${target} 缺少: ${missing[*]}")
        fi
        continue
    fi

    if ! install_engine "${name}" "${target}" "${WORK_DIR}"; then
        FAILURES+=("${name} 安装失败")
    fi
done

if [ ${#FAILURES[@]} -gt 0 ]; then
    echo
    echo "安装结果:"
    printf '  - %s\n' "${FAILURES[@]}"
    exit 1
fi

echo
if [ "${CHECK_ONLY}" -eq 1 ]; then
    echo "全部引擎布局完整。"
else
    echo "完成。可用 'ctest -R resr_engine_tests' 验证引擎可用性探测。"
fi
exit 0
