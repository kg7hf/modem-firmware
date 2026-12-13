# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Reset the DK1 and hold stage 1 in its update mode: DDR up, nothing else
# running (no stage 2, no M4, no watchdog), so the debugger can load an image
# into the DDR.  The board boots from its SD card (SW1: BOOT0 = ON,
# BOOT2 = ON), and the card holds stage 1.
#
# It runs boot/stm32mp15/tools/fsbl_update.py --hold on the console port and
# pulses NRST through the ST-LINK (srst_pulse.cfg) while that calls stage 1.
# VS Code's "hold stage 1" task runs it before a debug session; nothing else
# may hold the ST-LINK or the console port.
#
#   powershell -ExecutionPolicy Bypass -File board/stm32mp157d-dk1/debug/hold_stage1.ps1 `
#       -OpenOcd <openocd.exe> -ScriptsMpu <dir> -ScriptsMcu <dir> -Port <console-port> [-Python python]

param(
    [Parameter(Mandatory)] [string] $OpenOcd,
    [Parameter(Mandatory)] [string] $ScriptsMpu,
    [Parameter(Mandatory)] [string] $ScriptsMcu,
    [Parameter(Mandatory=$true)] [string] $Port,
    [string] $Python = "python"
)

$ErrorActionPreference = "Stop"
$project = (Resolve-Path "$PSScriptRoot/../../..").Path
$debug = "$project/board/stm32mp157d-dk1/debug"

if (Get-Process openocd -ErrorAction SilentlyContinue) {
    throw "OpenOCD is already running: end that debug session first."
}

$out = New-TemporaryFile
$err = New-TemporaryFile
$hold = Start-Process -FilePath $Python -PassThru -NoNewWindow `
    -ArgumentList @("$project/boot/stm32mp15/tools/fsbl_update.py", $Port, "--hold", "--wait", "20") `
    -RedirectStandardOutput $out -RedirectStandardError $err
$null = $hold.Handle   # Windows PowerShell keeps ExitCode only once the handle is taken

try {
    Start-Sleep -Milliseconds 500   # the port open and calling before the reset
    if ($hold.HasExited) {
        throw "fsbl_update.py stopped: $(Get-Content -Raw $err)"
    }

    $pulse = Start-Process -FilePath $OpenOcd -PassThru -WindowStyle Hidden `
        -ArgumentList @("-s", $ScriptsMpu, "-s", $ScriptsMcu, "-f", "$debug/stm32mp15x_dk_a7.cfg", "-f", "$debug/srst_pulse.cfg")
    if (-not $pulse.WaitForExit(15000)) {
        throw "OpenOCD did not finish the reset pulse."
    }

    if (-not $hold.WaitForExit(25000)) {
        $hold.Kill()
        throw "Stage 1 did not answer."
    }
    Get-Content $out
    if ($hold.ExitCode -ne 0) {
        throw "Stage 1 is not holding: $(Get-Content -Raw $err)"
    }
}
finally {
    Remove-Item $out, $err -ErrorAction SilentlyContinue
}
