#!/usr/bin/env python3
"""Build a clean, MT6789/SAN-I-050-compatible ARM64 WinPE RAM recovery image on E:.
Replaces old 06/11/2026 P13001L-only drivers inside a copy of CheckpointR90 boot.wim with:
  - 21/12/2026 MT6789-compatible P13UsbConsole.sys (COM8 P13WIN READY 2!)
  - MT6789_UFSHCI_Storage (MtkUfshciBus ACPI\\MTKU0001 + MtkUfshciDisk)
  - MID_UART_PogoDock (MT6789 keyboard/trackpad)
ZERO writes to D:; verifies full SHA-256 readback of sources/boot.wim inside the GPT image.
"""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess

BASE_IMG   = Path(r"D:\PORT\iOS 27\edk2-UEFI-mtk\Build\WinPE-P13001L\CheckpointR90\winpe-checkpoint-r90.img")
BASE_WIM   = Path(r"D:\PORT\iOS 27\edk2-UEFI-mtk\Build\WinPE-P13001L\CheckpointR90\boot.wim")
WIMLIB     = Path(r"E:\driver_from_D\Tools\wimlib\wimlib-imagex.exe")
USB_SYS    = Path(r"E:\driver_from_D\UsbConsoleBridge\P13UsbConsole.sys")
UFS_PARENT = Path(r"E:\driver_from_D\FINAL_DRIVER\P13001L\MT6789\Windows\build\MT6789_UFSHCI_Storage\Parent")
UFS_CHILD  = Path(r"E:\driver_from_D\FINAL_DRIVER\P13001L\MT6789\Windows\build\MT6789_UFSHCI_Storage\Child")
POGO_DIR   = Path(r"E:\driver_from_D\FINAL_DRIVER\P13001L\P13001L\Windows\build\MID_UART_PogoDock")
TEST_CER   = Path(os.environ.get("MALI_TEST_CERT_CER", "P13Test.cer"))

OUT_DIR    = Path(r"E:\driver_from_D\Build\WinPE_MT6789_Recovery")
OUT_WIM    = OUT_DIR / "boot.wim"
OUT_IMG    = OUT_DIR / "winpe-mt6789-recovery.img"
STARTNET   = OUT_DIR / "startnet.cmd"

STARTNET_CONTENT = r"""@echo off
title SAN I MT6789 ARM64 WinPE Recovery (P13UsbConsole + MtkUfshci + MidUartPogo)
set P13BIN=%SYSTEMROOT%\System32\P13Pogo
set P13USB=%SYSTEMROOT%\System32\P13Usb
set MTKUFS=%SYSTEMROOT%\System32\MtkUfs
set MTKPOGO=%SYSTEMROOT%\System32\MtkPogo
mkdir X:\RecLog 2>nul

echo [1/4] wpeinit + trusting P13Test.cer...
wpeinit
%P13BIN%\p13ctl.exe --trust >X:\RecLog\trust.log 2>&1
certutil -addstore Root %P13BIN%\P13Test.cer >>X:\RecLog\trust.log 2>&1
certutil -addstore TrustedPublisher %P13BIN%\P13Test.cer >>X:\RecLog\trust.log 2>&1

echo [2/4] Starting MT6789 P13UsbConsole + P13WIN COM8 agent...
sc query P13UsbConsole >X:\RecLog\usb-svc.log 2>&1
if errorlevel 1 (
    sc create P13UsbConsole type= kernel start= demand binPath= system32\drivers\P13UsbConsole.sys >>X:\RecLog\usb-svc.log 2>&1
)
sc start P13UsbConsole >>X:\RecLog\usb-svc.log 2>&1
start "P13001L USB agent" /b %P13USB%\p13usb.exe --serve >X:\RecLog\p13usb-agent.log 2>&1

echo [3/4] Binding MT6789 UFS Storage (ACPI\MTKU0001 + MTKUFSHCI\USERDATAWRITABLE)...
%P13BIN%\devcon.exe dp_add %MTKUFS%\Parent\MtkUfshciBus.inf >X:\RecLog\ufs-parent-stage.log 2>&1
%P13BIN%\devcon.exe dp_add %MTKUFS%\Child\MtkUfshciDisk.inf >X:\RecLog\ufs-child-stage.log 2>&1
%P13BIN%\devcon.exe update %MTKUFS%\Parent\MtkUfshciBus.inf "ACPI\MTKU0001" >X:\RecLog\ufs-parent-bind.log 2>&1
%P13BIN%\devcon.exe rescan >X:\RecLog\ufs-rescan.log 2>&1
%P13BIN%\devcon.exe update %MTKUFS%\Child\MtkUfshciDisk.inf "MTKUFSHCI\USERDATAWRITABLE" >X:\RecLog\ufs-child-bind.log 2>&1
%P13BIN%\devcon.exe status "ACPI\MTKU0001" >X:\RecLog\ufs-status.log 2>&1
%P13BIN%\devcon.exe status "MTKUFSHCI\USERDATAWRITABLE" >>X:\RecLog\ufs-status.log 2>&1

echo [4/4] Installing MID UART Pogo Keyboard/Trackpad (ROOT\MIDUARTPOGO)...
%P13BIN%\devcon.exe install %MTKPOGO%\MidUartPogoDock.inf ROOT\MIDUARTPOGO >X:\RecLog\pogo-install.log 2>&1
%P13BIN%\devcon.exe update %P13BIN%\P13Vhf.inf HID_DEVICE_SYSTEM_VHF >X:\RecLog\pogo-vhf.log 2>&1

echo SAN I MT6789 WinPE Recovery Ready! USB COM8 agent running.
exit /b 0
""".replace("\n", "\r\n")


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while chunk := f.read(4 * 1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def replace_fat32_boot_wim(img_path: Path, new_wim: Path):
    """Replace /sources/boot.wim inside partition 1 (offset 1 MiB) of a GPT FAT32 image
    and verify byte-exact SHA-256 readback through the FAT32 cluster chain."""
    part_off = 2048 * 512  # 1 MiB
    new_bytes = new_wim.read_bytes()
    expected_sha = hashlib.sha256(new_bytes).hexdigest()

    with img_path.open("r+b") as f:
        f.seek(part_off)
        bpb = f.read(512)
        bps = struct.unpack_from("<H", bpb, 11)[0]
        spc = bpb[13]
        rsvd = struct.unpack_from("<H", bpb, 14)[0]
        nfats = bpb[16]
        fatsz = struct.unpack_from("<I", bpb, 36)[0]
        root_clus = struct.unpack_from("<I", bpb, 44)[0]
        tot_sec = struct.unpack_from("<I", bpb, 32)[0]
        assert bps == 512 and fatsz > 0 and nfats == 2

        fat_off = part_off + rsvd * bps
        data_off = fat_off + nfats * fatsz * bps
        clus_bytes = spc * bps
        max_clus = (tot_sec - rsvd - nfats * fatsz) // spc + 1

        f.seek(fat_off)
        fat = bytearray(f.read(fatsz * bps))

        def get_fat(c):
            return struct.unpack_from("<I", fat, c * 4)[0] & 0x0FFFFFFF

        def set_fat(c, v):
            old = struct.unpack_from("<I", fat, c * 4)[0]
            struct.pack_into("<I", fat, c * 4, (old & 0xF0000000) | (v & 0x0FFFFFFF))

        def clus_off(c):
            return data_off + (c - 2) * clus_bytes

        def find_entry(dir_clus, name83: bytes):
            c = dir_clus
            while 2 <= c < 0x0FFFFFF8:
                f.seek(clus_off(c))
                buf = f.read(clus_bytes)
                for off in range(0, clus_bytes, 32):
                    if buf[off:off + 11] == name83:
                        hi = struct.unpack_from("<H", buf, off + 20)[0]
                        lo = struct.unpack_from("<H", buf, off + 26)[0]
                        sz = struct.unpack_from("<I", buf, off + 28)[0]
                        return clus_off(c) + off, (hi << 16) | lo, sz
                c = get_fat(c)
            raise RuntimeError(f"FAT32 entry {name83!r} not found")

        _, src_clus, _ = find_entry(root_clus, b"SOURCES    ")
        de_off, old_clus, old_sz = find_entry(src_clus, b"BOOT    WIM")
        print(f"FAT32 /sources/boot.wim found: old_clus={old_clus} old_sz={old_sz} new_sz={len(new_bytes)}")

        # Free old cluster chain
        c = old_clus
        freed = 0
        while 2 <= c < 0x0FFFFFF8:
            nxt = get_fat(c)
            set_fat(c, 0)
            freed += 1
            c = nxt
        print(f"Freed {freed} old clusters")

        # Allocate needed free clusters
        need = (len(new_bytes) + clus_bytes - 1) // clus_bytes
        alloc = []
        for c in range(2, max_clus + 1):
            if get_fat(c) == 0:
                alloc.append(c)
                if len(alloc) == need:
                    break
        if len(alloc) < need:
            raise RuntimeError(f"Not enough free FAT32 clusters: need {need}, found {len(alloc)}")

        # Link FAT chain & write file data
        for i, c in enumerate(alloc):
            set_fat(c, alloc[i + 1] if i + 1 < need else 0x0FFFFFFF)
            chunk = new_bytes[i * clus_bytes:(i + 1) * clus_bytes]
            if len(chunk) < clus_bytes:
                chunk = chunk + bytes(clus_bytes - len(chunk))
            f.seek(clus_off(c))
            f.write(chunk)

        # Update directory entry first cluster & file size
        first_c = alloc[0]
        f.seek(de_off + 20)
        f.write(struct.pack("<H", (first_c >> 16) & 0xFFFF))
        f.seek(de_off + 26)
        f.write(struct.pack("<HI", first_c & 0xFFFF, len(new_bytes)))

        # Write both FAT copies
        f.seek(fat_off)
        f.write(fat)
        f.seek(fat_off + fatsz * bps)
        f.write(fat)
        f.flush()

        # Full SHA-256 readback verification via FAT32 chain!
        h = hashlib.sha256()
        rem = len(new_bytes)
        c = first_c
        while rem > 0:
            assert 2 <= c < 0x0FFFFFF8
            f.seek(clus_off(c))
            take = min(rem, clus_bytes)
            h.update(f.read(take))
            rem -= take
            c = get_fat(c)
        assert c >= 0x0FFFFFF8
        got_sha = h.hexdigest()
        assert got_sha == expected_sha, f"Readback SHA mismatch: {got_sha} != {expected_sha}"
        print(f"FAT32 READBACK SHA-256 VERIFIED: {got_sha}")


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    STARTNET.write_bytes(STARTNET_CONTENT.encode("ascii"))

    print(f"[1/4] Copying base boot.wim -> {OUT_WIM}...", flush=True)
    shutil.copyfile(BASE_WIM, OUT_WIM)

    # Stage clean folder tree for wimlib update
    stage_ufs = OUT_DIR / "stage_ufs"
    if stage_ufs.exists():
        shutil.rmtree(stage_ufs)
    shutil.copytree(UFS_PARENT, stage_ufs / "Parent")
    shutil.copytree(UFS_CHILD,  stage_ufs / "Child")

    cmds = [
        f'add "{USB_SYS}" "/Windows/System32/drivers/P13UsbConsole.sys"',
        f'add "{USB_SYS}" "/Windows/System32/P13Usb/P13UsbConsole.sys"',
        f'add "{TEST_CER}" "/Windows/System32/P13Pogo/P13Test.cer"',
        f'add "{stage_ufs}" "/Windows/System32/MtkUfs"',
        f'add "{POGO_DIR}" "/Windows/System32/MtkPogo"',
        f'add "{STARTNET}" "/Windows/System32/startnet.cmd"',
    ]
    print("[2/4] Updating boot.wim with MT6789 P13UsbConsole + MtkUfshci + MidUartPogo...", flush=True)
    subprocess.run([str(WIMLIB), "update", str(OUT_WIM), "1"],
                   input=("\n".join(cmds) + "\n").encode("utf-8"), check=True)
    subprocess.run([str(WIMLIB), "verify", str(OUT_WIM)], check=True)

    print(f"[3/4] Copying GPT template -> {OUT_IMG}...", flush=True)
    shutil.copyfile(BASE_IMG, OUT_IMG)

    print("[4/4] Injecting updated boot.wim into FAT32 GPT partition & verifying SHA-256...", flush=True)
    replace_fat32_boot_wim(OUT_IMG, OUT_WIM)
    print(f"SUCCESS: {OUT_IMG} ({OUT_IMG.stat().st_size} B) SHA-256={sha256_file(OUT_IMG)}", flush=True)


if __name__ == "__main__":
    main()
