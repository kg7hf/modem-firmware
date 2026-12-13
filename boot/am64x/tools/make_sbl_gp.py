# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Package TI's SK bootloader (SBL) for a GP AM64x: the boot ROM's image.

TI's MCU+ SDK ships its SK bootloaders prebuilt only for HS-FS parts.  The
SK-AM64 here is GP (general purpose, no secure boot), so this packages the
SDK's compiled bootloader (sbl_uart or sbl_ospi .release.bin, built for the
SK) with TI's GP system firmware and the SDK's default board configuration,
behind the X.509 header the boot ROM reads, using the SDK's own
rom_image_gen.py and its degenerate signing key (GP parts do not check the
signature).  The same recipe the bring-up project used for the UART SBL:

    rom_image_gen.py --swrv 1 --sbl-bin SBL --sysfw-bin SYSFW --boardcfg-blob BCFG
        --sbl-loadaddr 0x70000000 --sysfw-loadaddr 0x44000 --bcfg-loadaddr 0x7B000
        --key rom_degenerateKey.pem --rom-image OUT

Needs Python, OpenSSL (Git for Windows has one: C:/Program Files/Git/
mingw64/bin) and:

    --sdk    the MCU+ SDK for AM64x 09.01.00.41 (or $MCU_PLUS_SDK_PATH)
    --sysfw  TI's GP system firmware, ti-sci-firmware-am64x-gp.bin v09.01.01
             from ti-linux-firmware (checked by its SHA-256)

    make_sbl_gp.py ospi build/sk-debug/sbl_ospi.gp.tiimage --sdk ... --sysfw ...
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SYSFW_SHA256 = "a8c19d2c74a3b7b59f6e572ca6cbf9c1b54c7bb5d17498bede963e9e41cc5e48"
GIT_OPENSSL_DIR = Path("C:/Program Files/Git/mingw64/bin")

SBL_LOAD = "0x70000000"
SYSFW_LOAD = "0x44000"
BOARDCFG_LOAD = "0x7B000"


def sdk_root(path: Path) -> Path:
    # The installer nests the SDK one level down.
    nested = path / path.name
    return nested if (nested / "tools").is_dir() else path


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("sbl", choices=["uart", "ospi"], help="which TI bootloader")
    parser.add_argument("output", type=Path)
    parser.add_argument("--sdk", type=Path, default=os.environ.get("MCU_PLUS_SDK_PATH"))
    parser.add_argument("--sysfw", type=Path, required=True)
    args = parser.parse_args(argv)

    if args.sdk is None:
        parser.error("give the SDK with --sdk or MCU_PLUS_SDK_PATH")

    sdk = sdk_root(args.sdk)
    sbl = sdk / f"examples/drivers/boot/sbl_{args.sbl}/am64x-sk/r5fss0-0_nortos/ti-arm-clang/sbl_{args.sbl}.release.bin"
    boardcfg = sdk / "source/drivers/sciclient/sciclient_default_boardcfg/am64x/boardcfg_blob.bin"
    signing = sdk / "tools/boot/signing"

    for needed in (sbl, boardcfg, signing / "rom_image_gen.py", signing / "rom_degenerateKey.pem", args.sysfw):
        if not needed.exists():
            print(f"make_sbl_gp: missing {needed}", file=sys.stderr)
            return 1

    if hashlib.sha256(args.sysfw.read_bytes()).hexdigest() != SYSFW_SHA256:
        print("make_sbl_gp: the system firmware is not TI's GP v09.01.01", file=sys.stderr)
        return 1

    env = dict(os.environ)

    if shutil.which("openssl") is None and (GIT_OPENSSL_DIR / "openssl.exe").exists():
        env["PATH"] = f"{GIT_OPENSSL_DIR}{os.pathsep}{env['PATH']}"

    with tempfile.TemporaryDirectory() as work_dir:
        work = Path(work_dir)
        # TI's script runs OpenSSL through the shell; run it directly instead
        # (the shell's search path is not reliable here).  Short local names:
        # the script passes file names to OpenSSL unquoted.
        script = (signing / "rom_image_gen.py").read_text()
        (work / "rom_image_gen.py").write_text(script.replace("shell=True", "shell=False"))

        for source, name in ((sbl, "sbl.bin"), (args.sysfw, "sysfw.bin"), (boardcfg, "bcfg.bin"),
                             (signing / "rom_degenerateKey.pem", "key.pem")):
            shutil.copyfile(source, work / name)

        command = [sys.executable, "rom_image_gen.py", "--swrv", "1", "--sbl-bin", "sbl.bin", "--sysfw-bin", "sysfw.bin",
                   "--boardcfg-blob", "bcfg.bin", "--sbl-loadaddr", SBL_LOAD, "--sysfw-loadaddr", SYSFW_LOAD,
                   "--bcfg-loadaddr", BOARDCFG_LOAD, "--key", "key.pem", "--rom-image", "out.tiimage"]
        result = subprocess.run(command, cwd=work, env=env, capture_output=True, text=True, check=False)

        if result.returncode != 0 or not (work / "out.tiimage").exists():
            print(result.stdout + result.stderr, file=sys.stderr)
            print("make_sbl_gp: rom_image_gen.py failed", file=sys.stderr)
            return 1

        image = (work / "out.tiimage").read_bytes()

    # The image is a DER certificate (its length in bytes 2-3, after the
    # 4-byte SEQUENCE header), then the three payloads unchanged.
    payload = sbl.read_bytes() + args.sysfw.read_bytes() + boardcfg.read_bytes()

    if image[4 + int.from_bytes(image[2:4], "big"):] != payload:
        print("make_sbl_gp: the payload after the certificate is not SBL + system firmware + board configuration", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"{args.output}: sbl_{args.sbl} for GP, {len(image)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
