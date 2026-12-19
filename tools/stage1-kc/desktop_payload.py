import argparse
import hashlib
import os
import struct
import tempfile
from pathlib import Path

from verify_stage1_kc import parse_adt_node


DESKTOP_26C60 = "3b2df38aad056551d33425bd9d5e813594fc1f423b932266712f5eb02f976231"
EARLY_RAMDISK = "de8d8a35751c0256568c8af39e77f916f3b2666d5ed0b81e2ade8e5a1034d179"


def strip_prepended_trust_module(data):
    """Undo add-gpu-bundle-trustcache.py's single prepended trust module.

    Augmented trust bundles keep the original module bytes untouched but add
    one module and therefore four bytes to the offset table. Reconstructing
    the original bundle lets the 26C60 policy recognize a known base cache
    even after local GPU-plugin CDHashes were attached.
    """
    if len(data) < 8:
        return None
    count = struct.unpack_from("<I", data, 0)[0]
    if count < 2:
        return None
    offsets = struct.unpack_from(f"<{count}I", data, 4)
    full_header = 4 + 4 * count
    if offsets[0] != full_header:
        return None
    module_end = offsets[1]
    if not (offsets[0] < module_end <= len(data)):
        return None
    module_length = module_end - offsets[0]
    base_offsets = [offset - module_length - 4 for offset in offsets[1:]]
    base_header = 4 + 4 * (count - 1)
    if base_offsets[0] != base_header:
        return None
    if any(start >= end for start, end in
           zip(base_offsets, base_offsets[1:] + [len(data) - module_length - 4])):
        return None
    return (struct.pack(f"<{count}I", count - 1, *base_offsets) +
            data[module_end:])


def desktop_payload(kernel, source=None):
    adt = Path(f"{kernel}.adt").read_bytes()
    root, end = parse_adt_node(adt)
    if end != len(adt):
        raise ValueError(f"{kernel}: ADT 长度不匹配")
    if root["props"]["model"].rstrip(b"\0") not in (b"Mac17,11", b"MacBookPro17,1"):
        return
    memory = root["children"]["chosen"]["children"]["memory-map"]["props"]
    if "RAMDisk" in memory:
        return
    target = Path(f"{kernel}.trustcache")
    if target.is_symlink():
        raise ValueError(f"{target}: 不接受符号链接")
    current_contents = target.read_bytes() if target.exists() else None
    current = (hashlib.sha256(current_contents).hexdigest()
               if current_contents is not None else None)
    if current == DESKTOP_26C60:
        return
    if current_contents is not None:
        base = strip_prepended_trust_module(current_contents)
        if base is not None and hashlib.sha256(base).hexdigest() in (
                DESKTOP_26C60, EARLY_RAMDISK):
            print(f"保留 {target.name} 上已附加的 owner trust 模块")
            return
    if source is None:
        raise ValueError(f"{target}: 与 26C60 桌面版本不匹配，请重新打包 KC 配套文件")
    if current not in (None, EARLY_RAMDISK):
        raise ValueError(f"{target}: 保留未知版本，不自动覆盖")
    contents = source.read_bytes()
    if hashlib.sha256(contents).hexdigest() != DESKTOP_26C60:
        raise ValueError(f"{source}: 与已验证的 26C60 桌面版本不匹配")
    if current:
        backup = target.with_suffix(".trustcache.pre-desktop")
        if not backup.exists():
            os.link(target, backup)
        if hashlib.sha256(backup.read_bytes()).hexdigest() != current:
            raise ValueError(f"{backup}: 已有备份与当前文件不一致")
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as output:
        temporary = Path(output.name)
        try:
            output.write(contents)
            output.flush()
            os.fsync(output.fileno())
            temporary.chmod(0o644)
            temporary.replace(target)
        finally:
            temporary.unlink(missing_ok=True)
    print(f"26C60 桌面配套文件已匹配 {target.name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("kernel", type=Path)
    parser.add_argument("--source", type=Path)
    args = parser.parse_args()
    if os.environ.get("X1E_MACOS_BUILD", "26C60") == "26C60":
        try:
            desktop_payload(args.kernel, args.source)
        except (ValueError, OSError, KeyError) as error:
            parser.error(str(error))
