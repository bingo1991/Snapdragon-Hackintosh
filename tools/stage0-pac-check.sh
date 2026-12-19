#!/bin/bash
# Stage 0.1 (handbook 01-routes-and-gates.md): does PAC work for an EL1 kernel under Gunyah on this laptop?
# Read-only, no root. Run once in the normal boot (with arm64.nopauth, the baseline) and once in a boot where
# arm64.nopauth was removed at the Limine menu (press E, delete it, F10). Each run writes one report to
# research/<date>-stage0-pac/<label>.txt; the label comes from the running command line.
#
# Evidence it collects:
#   - the kernel's ID_AA64ISAR1/2_EL1 override lines ("forced to 0" = the CPU reports the field, nopauth hid it)
#   - "paca pacg" in /proc/cpuinfo for every CPU, and AT_HWCAP bits 30 (PACA) and 31 (PACG)
#   - a user-space PAC round trip with pacia1716/autia1716 (hint-space instructions: a NOP when PAC is off,
#     so the test can never fault) and, only when HWCAP_PACG is set, a pacga
# A kernel that booted with PAC enabled already wrote the key registers at EL1; reaching this script in that
# boot is itself the proof that Gunyah did not trap those writes.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT_DIR="$HERE/../research/$(date +%F)-stage0-pac"
mkdir -p "$OUT_DIR"
if grep -qw arm64.nopauth /proc/cmdline; then LABEL=baseline-nopauth; else LABEL=without-nopauth; fi
OUT="$OUT_DIR/$LABEL-$(date +%H%M%S).txt"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cat > "$TMP/pac.c" <<'EOF'
#include <stdio.h>
#include <stdint.h>
#include <sys/auxv.h>
#ifndef HWCAP_PACA
#define HWCAP_PACA (1UL << 30)
#endif
#ifndef HWCAP_PACG
#define HWCAP_PACG (1UL << 31)
#endif
int main(void) {
  unsigned long hw = getauxval(AT_HWCAP);
  uint64_t ptr = 0x0000aaaabbbbcc00ULL, mod = 0x1234;
  register uint64_t x17 __asm__("x17") = ptr;
  register uint64_t x16 __asm__("x16") = mod;
  __asm__ volatile("pacia1716" : "+r"(x17) : "r"(x16));   /* hint #8: NOP without PAC */
  uint64_t signed_ptr = x17;
  __asm__ volatile("autia1716" : "+r"(x17) : "r"(x16));   /* hint #12 */
  uint64_t auth_ptr = x17;
  printf("hwcap PACA=%d PACG=%d\n", !!(hw & HWCAP_PACA), !!(hw & HWCAP_PACG));
  printf("pacia1716: %#018llx -> %#018llx (%s)\n", (unsigned long long)ptr, (unsigned long long)signed_ptr,
         signed_ptr != ptr ? "SIGNED: PAC active at EL0" : "unchanged: PAC off");
  printf("autia1716: %#018llx (%s)\n", (unsigned long long)auth_ptr,
         auth_ptr == ptr ? "restored" : "MISMATCH");
  if (hw & HWCAP_PACG) {
    uint64_t g;
    __asm__ volatile(".arch_extension pauth\n pacga %0, %1, %2" : "=r"(g) : "r"(ptr), "r"(mod));
    printf("pacga: %#018llx (%s)\n", (unsigned long long)g, g ? "generic key works" : "zero");
  } else {
    printf("pacga: skipped (no HWCAP_PACG)\n");
  }
  return 0;
}
EOF
cc -O1 -march=armv8.3-a -o "$TMP/pac" "$TMP/pac.c"

{
  echo "# stage 0.1 PAC check, $(date '+%F %T'), label $LABEL, kernel $(uname -r)"
  echo "## boot"; echo "booted at $(uptime -s)"; efibootmgr 2>/dev/null | head -1 || true
  echo "## /proc/cmdline"; cat /proc/cmdline
  echo "## kernel log: PAC-related lines"
  journalctl -k -b --no-pager -q -o cat 2>/dev/null | grep -iE 'ID_AA64ISAR[12]|authentication|pauth|ptr.?auth' || echo "(none)"
  echo "## /proc/cpuinfo: CPUs listing paca / pacg"
  total=$(grep -c '^processor' /proc/cpuinfo)
  echo "paca on $(grep '^Features' /proc/cpuinfo | grep -cw paca) of $total CPUs; pacg on $(grep '^Features' /proc/cpuinfo | grep -cw pacg) of $total CPUs"
  echo "## AT_HWCAP"; LD_SHOW_AUXV=1 /bin/true | grep -E 'AT_HWCAP:'
  echo "## user-space PAC round trip"; "$TMP/pac"
  echo "## kernel log: errors this boot (first 15)"
  journalctl -k -b --no-pager -q -o cat -p err 2>/dev/null | head -15 || true
} | tee "$OUT"
echo "report: $OUT"
