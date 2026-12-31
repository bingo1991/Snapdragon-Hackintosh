# How it works

[简体中文](../zh-CN/architecture.md) · [繁體中文](../zh-TW/architecture.md) · **English**

This fork targets the **ASUS Vivobook S 15 S5507QAD**: X1E-78-100, 32 GB, Adreno X1-85, 2880×1620 OLED, no touchscreen and active cooling. The Lenovo Yoga Slim 7x is the upstream baseline for shared code and regression comparison.

## Boot chain

```text
Power on
  └─ Stock UEFI (Gunyah at EL2)
       └─ Internal NVMe ESP: EFI/UniXNU/UniXNU.efi
            └─ DarwinBoot.efi
                 ├─ kc-x1e.macho
                 ├─ ASUS ADT
                 ├─ trustcache / GPU addon
                 └─ ExitBootServices
                      └─ XNU (EL1, 12-core 3-cluster SMP)
                           └─ ASUS native kexts + Apple kexts
                                └─ launchd → WindowServer → desktop
```

The UniXNU menu uses:

1. `Windows Boot Manager`: default entry, chainloaded from its existing ESP file.
2. `Ubuntu Linux`: chainloaded from its existing ESP file.
3. `macOS 27 (native GPU)`: the ASUS hardware-verified desktop path.
4. `macOS 27 (CPU graphics, 60 Hz)`: reduced-rate fallback and diagnostic path.
5. `macOS 27 (native GPU, USB4/TB4)`: optional USB4 profile, enabled after building with `X1E_USB4=1`.
6. Firmware boot-manager exit and restart actions.

## Machine-specific layer

`X1E_MACHINE=asus-vivobook-s15` in `config/machine.env` selects:

- `tools/stage1-kernel/build_x1e_adt.py`: ASUS keyboard/trackpad wiring and root `compatible`; no touchscreen or Yoga notch properties.
- `tools/stage1-kc/X1EMachineDefs.h`: panel, firmware directory and capability macros.
- `tools/stage1-kc/build-kc-x1e.sh`: ASUS wiring, firmware paths and machine compile definitions.

Main hardware differences:

| Subsystem | ASUS S5507QAD | Upstream Yoga reference |
| --- | --- | --- |
| Panel | 2880×1620, 340×190 mm, no notch or touch | 2944×1840, 90 Hz, touch |
| Keyboard | GENI `0x00B94000`, I²C `0x3A`, 0B05:4543, reports `0x36/0x37` | GENI `0x00B80000`, I²C `0x3A`, 048D:8987, `0x32/0x33` |
| Touchpad | GENI `0x00B80000`, I²C `0x15`, 093A:3016 | GENI `0x00B80000`, I²C `0x2C` |
| USB | MP `0x0A400000` (two right USB-A), C `0x0A600000/0x0A800000`, TF `0x0A200000` | Yoga three-controller table |
| Audio | One WSA bus `0x06B10000`, 2× WSA884x, shared reset GPIO12, stereo | Two WSA buses, four speakers |
| Camera | OV02C10 → CSIPHY4 → full CSID0 → IFE0; no shutter or privacy LED | CSID-lite0 → IFE-lite0; shutter/LED pins |

## Native drivers

All drivers remain clean-room: Linux/Windows drivers and ACPI/device trees are specifications only; GPL driver code is not copied into Darwin.

| Directory | Driver | ASUS status |
| --- | --- | --- |
| `native-nvme/` | X1ENVMeBlock | Measured: p19 APFS, p20 iSC, write whitelist and log ring |
| `native-display/` | X1EGopDisplay | Measured: no notch and desktop; default 1440×810 exact 2× HiDPI@120 passes; only exact 2× and native 2880×1620 1× modes are exposed |
| `native-gpu/` | X1EAdreno* + NativeAdrenoMetalV2 | Measured: GPU Native desktop and acceleration; the Linux-rebuilt Photos Color XR bundle supports Photos and WindowServer |
| `native-input/` | X1EI2CHID | Measured: ASUS basic keyboard/pointer path; touchpad gestures, Fn brightness/volume keys and keyboard backlight manually verified normal (2026-12-21) |
| `native-usb/` | X1EUsbXhci | ASUS topology implemented; full peripheral regression pending |
| `native-wifi/` | X1EWifi | Measured: scans and associates with 5 GHz; occasional first-boot `en0`/radio race |
| `native-bt/` | X1EBluetooth | Boot arguments retained; practical use pending |
| `native-audio/` | X1EAudio + CoreAudio HAL | Measured: ASUS single bus/stereo, universal HAL, CoreAudio input/output and speaker playback work |
| `native-camera/` | X1ECamera + CMIO | Measured: ASUS full CSID0/IFE0 capture works; sensor HFLIP/VFLIP correct the 180° orientation |
| `native-video/` | X1EVpu33 | Firmware path selected for ASUS; not part of the current confirmed main chain |
| `native-cdsp/` | X1ECdspNpu | Retained as upstream experimental path |
| `native-aes/` | X1ESoftwareAES, X1EEAN | Platform replacement components |

## Build and validation without an Apple Silicon Mac

```text
Self-supplied IPSW
  ├─ DVM inputs ──► os.raw / SystemOS / AppOS / kernelcache / trustcache inputs
  ├─ DVM APFS tools + linux-apfs-rw
  │    ├─ build main APFS container (System/Data/Preboot/VM/Update)
  │    ├─ build iSC (xART/iSCPreboot/Hardware)
  │    └─ merge SystemOS cryptex and repair cloneinfo_xid
  └─ Linux compiler stack
       ├─ XNU + native kexts → KC/ADT/gpuaddon
       ├─ UniXNU + DarwinBoot → AArch64 PE/EFI
       ├─ cctools + link-only stubs → arm64e Metal plugin
       └─ clang/lld → arm64 HAL, supplicant, camera tools

Offline targeting: QEMU + linux-apfs-rw → p19/p20 without host mounting
Load-chain check: QEMU + AAVMF on the real ESP → UniXNU → DarwinBoot hand-off
Hardware validation: reboot ASUS into the new KC; log ring at the end of p20
```

No Mac host is required. Inside the target macOS, its built-in `codesign` is used only to activate local system extensions; that is separate from requiring a Mac for builds.

## Safety design

- `X1ENVMeBlock` accepts writes only inside `X1E_NVME_SAFE_FIRST..X1E_NVME_SAFE_LAST` and the APFS/iSC partitions. If no qualifying partition exists, the whole disk remains read-only.
- Test boots use one-shot `BootNext` and preserve Ubuntu/Windows entries and files.
- Offline write tools (`qemu-apfs-install-files.py`, `qemu-apfs-gpu-install.sh`, and the seed scripts) refuse mounted partitions and verify results. Run `tools/apfs-repair-cloneinfo.py --repair` after offline Data-volume changes.
- `config/machine.env` is git-ignored; each machine must generate independent identity and disk ranges.
- Native kexts use deterministic allocation slots in the KC. `verify_fileset_layout.py` enforces structural invariants at build time; historical absolute addresses are not an ABI.
