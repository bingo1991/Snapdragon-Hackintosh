#!/bin/bash
# Shallow-clone (or refresh) the reference projects listed in docs/handbook/07-references-map.md into refs/.
# refs/ is git-ignored; the clones are read-only study material. Nothing here is built or executed.
#
# Usage: tools/fetch-refs.sh [--update]
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p refs

REPOS=(
  UniXNU/UniXNU UniXNU/DarwinBoot UniXNU/ArmCpu UniXNU/ArmDTPlatform UniXNU/Adreno740 UniXNU/AdrenoMetal
  UniXNU/GopFramebuffer UniXNU/Ath12kWifi UniXNU/ShengHidInput UniXNU/ShengUfs UniXNU/QcomBaseband
  UniXNU/UniXNU-sm8550-common UniXNU/UniXNU-sheng IssacL04/UniXNU-sm8750-common lenzhang/UniXNU-xiaomipad8pro
  Emilelu/UniXNU-sm8475-common
  Snapintosh/Snapintosh Snapintosh/q1n1 Snapintosh/SnapI2CHID Snapintosh/SnapAdreno Snapintosh/air2ir3 adamikoo/Snapintosh
  TravMurav/slbounce stephan-gh/qebspil sqlsec/meridian-woa
  CrossDarwin/macOS-ForSheng chiba233/Trogdor-ipadOS ry-diffusion/Chlorophyll yzddmr6/apfsprogs u0er/Unixnu-WCN7860-WiFiDriver
  yzddmr6/onepluspad-2pro-macos
  Denis0x00/UniXNU-j716f UniXNU/LLM-Docs UniXNU/NativeMetal
  zheznanohana/nekodrop
)

# Repos the build reads from are pinned to the commits the published binaries were built from; --update leaves them
# there. Everything else is study material and follows the default branch.
declare -A PIN=(
  [UniXNU/UniXNU]=60f73051caf28c05c8833412d10a07d5dab2943e          # package/ for build-unixnu-efi.sh
  [UniXNU/DarwinBoot]=5243c68ec332a227fe3680cd5da6d5a0e127035c      # patches/efi/*.patch apply here, not on later main
  [lenzhang/UniXNU-xiaomipad8pro]=223b22cc92e5acff648c715b906cb41df5c450a1  # xhci-abi.py + usb-xhci ABI data, video fixtures
  [UniXNU/NativeMetal]=f884d7ea60213e366d6b3da4d3427ac151b41ad2      # base of NativeMetal-x1e-v59.patch
  [UniXNU/Ath12kWifi]=61c3fac122ccfdc54c4adc70eae93c545918928c       # base of Ath12kWifi-x1e-overlay.patch
)

pin() {  # check out the pinned commit of $1 in $2 (a shallow clone fetches just that commit)
  local want="${PIN[$1]:-}"
  [ -n "$want" ] || return 0
  [ "$(git -C "$2" rev-parse HEAD)" = "$want" ] && return 0
  git -C "$2" fetch -q --depth 1 --filter=blob:limit=2m origin "$want" && git -C "$2" checkout -q --detach "$want" \
    && echo "pinned  $1 -> ${want:0:7}" || { echo "ERROR: cannot check out $1 at $want" >&2; return 1; }
}

for r in "${REPOS[@]}"; do
  d="refs/${r//\//_}"
  if [ -d "$d/.git" ]; then
    if [ -n "${PIN[$r]:-}" ]; then
      pin "$r" "$d"
    elif [ "${1:-}" = --update ]; then
      if git -C "$d" pull -q --ff-only 2>/dev/null; then
        echo "updated $r"
      else
        def_branch=$(git -C "$d" ls-remote --symref origin HEAD 2>/dev/null | awk '/^ref: refs\/heads\//{sub(/^refs\/heads\//,"",$2); print $2; exit}')
        if [ -n "${def_branch:-}" ] && git -C "$d" fetch -q --depth 1 --filter=blob:limit=2m origin "$def_branch" 2>/dev/null && git -C "$d" checkout -q -B "$def_branch" FETCH_HEAD 2>/dev/null; then
          echo "switched $r -> $def_branch"
        else
          echo "kept    $r"
        fi
      fi
    else
      echo "kept    $r"
    fi
  else
    # blobs over 2 MiB (images, firmware dumps, prebuilt archives) are skipped; source and docs are small
    timeout 600 git clone -q --depth 1 --filter=blob:limit=2m "https://github.com/$r" "$d" && echo "cloned  $r" && pin "$r" "$d"
  fi
done
du -sh refs
