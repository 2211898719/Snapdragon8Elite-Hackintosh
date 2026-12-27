#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# macOS orchestrates an isolated Debian build. Never mount an image on the Mac.
set -euo pipefail
export PATH="/usr/local/bin:/opt/homebrew/bin:/Applications/Docker.app/Contents/Resources/bin:/usr/bin:/bin:/usr/sbin:/sbin"
umask 077
root=$(cd "$(dirname "$0")/.." && pwd -P)
stop() { printf '%s\n' "$*" >&2; exit 1; }
select_input() {
    /usr/bin/osascript -e "POSIX path of (choose file with prompt \"$1\")"
}
absolute_file() {
    [[ -f "$1" && ! -L "$1" ]] || stop '请选择普通文件，不能使用链接或设备。'
    printf '%s/%s\n' "$(cd "$(dirname "$1")" && pwd -P)" "$(basename "$1")"
}
if [[ $# == 0 ]]; then
    baseline=$(select_input '选择这台平板上一次成功启动的个人 RAM 文件')
    gpt=$(select_input '选择这台平板当前的 LUN0 主 GPT 头备份')
    state=$(select_input '选择平板 Client2.command 导出的 tablet.state')
    folder=$(/usr/bin/osascript -e 'POSIX path of (choose folder with prompt "选择用于保存临时启动文件的本地目录")')
elif [[ $# == 4 ]]; then
    baseline=$1; gpt=$2; state=$3; folder=$4
else
    stop 'bash Mac/Build.command BASELINE GPT STATE PARENT_DIRECTORY'
fi
baseline=$(absolute_file "$baseline")
gpt=$(absolute_file "$gpt")
state=$(absolute_file "$state")
folder=$(cd "$folder" && pwd -P)
for item in "$root" "$baseline" "$gpt" "$state" "$folder"; do
    [[ $item != *:* && $item != *,* && $item != *$'\n'* ]] || stop '路径中请勿含冒号、逗号或换行。'
done
command -v docker >/dev/null || stop '请先安装 Docker Desktop 并启动本机 Docker。'
case "$(docker context inspect --format '{{.Endpoints.docker.Host}}')" in
    unix://*) ;;
    *) stop '仅支持本机 Docker。' ;;
esac
[[ -z "${DOCKER_HOST:-}" ]] || stop '请清除 DOCKER_HOST 后使用本机 Docker。'
docker info >/dev/null 2>&1 || stop '请启动本机 Docker Desktop。'
runtime=piano-update-16-512:bookworm
docker build -t "$runtime" - < "$root/Mac/Dockerfile"
out=$(mktemp -d "$folder/Piano-Local.XXXXXXXX")
trap 'rmdir "$out" 2>/dev/null || true' EXIT
docker run --rm --network none --read-only --cap-drop ALL --security-opt no-new-privileges \
    --user "$(id -u):$(id -g)" --tmpfs /tmp:rw,size=1200m \
    -v "$root:/kit:ro" -v "$baseline:/input/base:ro" -v "$gpt:/input/gpt:ro" \
    -v "$state:/input/state:ro" -v "$out:/output:rw" \
    "$runtime" build --baseline /input/base --gpt /input/gpt --state /input/state --out /output/ram
# macOS Perl can reject C.UTF-8 inherited from a Linux terminal. Keep
# the user's locale for folder selection and scope this to the verifier.
(cd "$out/ram" && LC_ALL=C /usr/bin/shasum -a 256 -c SHA256SUMS)
printf '临时启动文件已生成，未连接平板或写入分区。\n%s\n' "$out/ram"
