#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Automated staged verification for X1E80100 Qualcomm Iris VPU33 HW HEVC encoder.
set -euo pipefail

KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
HOST="${1:-user@asus.local}"
OUT="${2:-research/$(date +%F)-vpu33-hw-encoder/probe-$(date +%H%M%S).txt}"
ACTION="${3:-probe}"
case "$ACTION" in probe|boot|encode) ;; *) exit 2 ;; esac
mkdir -p "$(dirname "$OUT")"
test ! -e "$OUT" || { echo "输出文件已存在，保留原始记录" >&2; exit 1; }

run_x1e() {
  ssh -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=yes \
      -o ConnectTimeout=8 -o ServerAliveInterval=6 -o ServerAliveCountMax=3 "$HOST" "$@"
}

{
  run_x1e "bash -s -- $ACTION" <<'REMOTE'
set -euo pipefail
uptime
sysctl debug.x1e_boot_wdog debug.x1e_vtpv_status debug.x1e_vpu_status
sysctl -n debug.x1e_vpu_status | grep -Eq '^st=(0|1) '
sudo -n sysctl -w debug.x1e_vpu_ctrl=1
sysctl -n debug.x1e_vpu_status | grep 'mdt=0.*pas9=0/0x1'
if [ "$1" = probe ]; then exit 0; fi
test "$(sysctl -n debug.x1e_boot_wdog)" = 0
test "$(sysctl -n debug.x1e_hb_wdog)" = 0
test "$(sysctl -n debug.x1e_hw_wdog)" = 0
sudo -n sysctl -w debug.x1e_hw_wdog=1
sudo -n sysctl -w debug.x1e_hb_wdog=75
finish_trial() {
    sysctl debug.x1e_vpu_status
    sudo -n sysctl -w debug.x1e_vpu_ctrl=0
    pgrep -x WindowServer >/dev/null
    sudo -n sysctl -w debug.x1e_hb_wdog=0
    sudo -n sysctl -w debug.x1e_hw_wdog=0
}
trap finish_trial EXIT
sudo -n sysctl -w debug.x1e_vpu_ctrl=2
sysctl -n debug.x1e_vpu_status | grep '^st=20 err=0 '
if [ "$1" = encode ]; then
    sudo -n sysctl -w debug.x1e_vpu_ctrl=3
    sysctl -n debug.x1e_vpu_status | grep 'stOk=1'
fi
REMOTE
} | tee "$OUT"
