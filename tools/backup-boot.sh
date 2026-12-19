#!/bin/bash
# Back up everything needed to restore booting on this laptop before any boot experiment (handbook 00-recovery.md).
# READ-ONLY on every disk: it only reads partitions, the GPT and UEFI variables, and writes into the backup folder.
#
# What it saves:
#   - both EFI system partitions as raw images (Linux ESP = the one mounted at /boot, Windows ESP = the vfat
#     partition holding EFI/Microsoft/Boot/bootmgfw.efi) and as file archives
#   - the primary and backup GPT (raw sectors) plus an `sfdisk --dump` text copy
#   - `efibootmgr -v`, the Limine configuration, /etc/default/limine and the running kernel command line
#   - sha256 of every file, and RESTORE.md with the matching restore commands
#
# Usage: sudo tools/backup-boot.sh [output-parent-dir]      (default: ~/boot-backups of the invoking user)
set -euo pipefail

[ "$(id -u)" = 0 ] || { echo "needs root: sudo $0" >&2; exit 1; }
USER_HOME=$(getent passwd "${SUDO_USER:-root}" | cut -d: -f6)
PARENT=${1:-"$USER_HOME/boot-backups"}
OUT="$PARENT/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"

LINUX_ESP=$(findmnt -n -o SOURCE /boot)
DISK=/dev/$(lsblk -n -l -o PKNAME "$LINUX_ESP")
[ "$(blkid -o value -s TYPE "$LINUX_ESP")" = vfat ] || { echo "$LINUX_ESP (/boot) is not vfat, stopping" >&2; exit 1; }

# Windows ESP: a vfat partition on the same disk that is not /boot and holds the Windows boot manager.
WIN_ESP=""
TMP=$(mktemp -d /tmp/espro.XXXXXX)
cleanup() { umount "$TMP" 2>/dev/null || true; rmdir "$TMP" 2>/dev/null || true; }
trap cleanup EXIT
for p in $(lsblk -n -l -p -o NAME "$DISK" | tail -n +2); do
  [ "$p" = "$LINUX_ESP" ] && continue
  [ "$(blkid -o value -s TYPE "$p" 2>/dev/null)" = vfat ] || continue
  mount -o ro "$p" "$TMP"
  if [ -n "$(find "$TMP" -maxdepth 4 -ipath '*/efi/microsoft/boot/bootmgfw.efi' 2>/dev/null | head -1)" ]; then
    WIN_ESP=$p
    tar -C "$TMP" -cf "$OUT/esp-windows-files.tar" .
  fi
  umount "$TMP"
  [ -n "$WIN_ESP" ] && break
done
[ -n "$WIN_ESP" ] || echo "warning: no Windows ESP found; only the Linux ESP is saved" >&2

sync
echo "disk $DISK, Linux ESP $LINUX_ESP, Windows ESP ${WIN_ESP:-none} -> $OUT"

# Raw images (read-only dd). /boot stays mounted; sync above flushes pending writes, nothing else writes to it now.
dd if="$LINUX_ESP" of="$OUT/esp-linux.img" bs=4M status=none
tar -C /boot -cf "$OUT/esp-linux-files.tar" .
[ -n "$WIN_ESP" ] && dd if="$WIN_ESP" of="$OUT/esp-windows.img" bs=4M status=none

# GPT: primary (LBA 0-33) and backup (last 33 sectors), raw, plus a text dump.
SECT=$(blockdev --getss "$DISK"); TOTAL=$(blockdev --getsz "$DISK")   # --getsz is in 512-byte units
LAST=$(( TOTAL * 512 / SECT ))
dd if="$DISK" of="$OUT/gpt-primary.bin" bs="$SECT" count=34 status=none
dd if="$DISK" of="$OUT/gpt-backup.bin" bs="$SECT" skip=$(( LAST - 33 )) count=33 status=none
sfdisk --dump "$DISK" > "$OUT/sfdisk-dump.txt"
lsblk -o NAME,SIZE,FSTYPE,PARTLABEL,PARTUUID,UUID,MOUNTPOINTS "$DISK" > "$OUT/lsblk.txt"

# Boot entries and configuration.
efibootmgr -v > "$OUT/efibootmgr-v.txt"
find /boot -maxdepth 3 -iname 'limine*.conf' -exec cp --parents {} "$OUT/" \;
cp /etc/default/limine "$OUT/etc-default-limine" 2>/dev/null || true
cat /proc/cmdline > "$OUT/proc-cmdline.txt"

cat > "$OUT/RESTORE.md" <<EOF
# 恢复说明（由 tools/backup-boot.sh 于 $(date '+%F %T') 生成）

磁盘 \`$DISK\`（扇区 $SECT 字节，共 $LAST 扇区）；Linux ESP \`$LINUX_ESP\`；Windows ESP \`${WIN_ESP:-无}\`。
**恢复前先确认设备名没变**（对照 \`lsblk.txt\`），并先校验：\`sha256sum -c SHA256SUMS\`。恢复操作都要写盘，按需只做其中一项。

1. 只恢复 Limine 配置（最常用）：\`sudo cp boot/limine.conf /boot/limine.conf\`（路径以本目录里实际保存的为准）
2. 恢复 Linux ESP 的文件：\`sudo tar -C /boot -xf esp-linux-files.tar\`
3. 整块恢复 Linux ESP（先 \`sudo umount /boot\`）：\`sudo dd if=esp-linux.img of=$LINUX_ESP bs=4M conv=fsync\`
4. 整块恢复 Windows ESP：\`sudo dd if=esp-windows.img of=${WIN_ESP:-<Windows ESP>} bs=4M conv=fsync\`
5. 恢复启动项：对照 \`efibootmgr-v.txt\` 用 \`efibootmgr\` 重建，或进 BIOS（F2）调整顺序；只想下次启动某项用 \`efibootmgr -n XXXX\`
6. 恢复分区表（极少需要，最后手段）：\`sudo sfdisk $DISK < sfdisk-dump.txt\`，或把 \`gpt-primary.bin\` 写回 LBA 0、\`gpt-backup.bin\` 写回最后 33 个扇区

在救援 U 盘系统里恢复时，先 \`lsblk\` 确认设备名，再执行上面的命令。
EOF

( cd "$OUT" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS )
[ -n "${SUDO_UID:-}" ] && chown -R "$SUDO_UID:$SUDO_GID" "$PARENT"
du -sh "$OUT"
echo "done. Copy $OUT to a USB stick as well."
