# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

<#
.SYNOPSIS
    Write the firmware to a microSD card so the STM32MP157 boots it.

.DESCRIPTION
    ERASES THE WHOLE CARD.  Creates a GPT with the "fsbl1" and "fsbl2"
    partitions, each holding stage 1 (ca7_fsbl.stm32), the "ssbl" partition
    holding stage 2 (ca7_core0_ddr.stage2, make_stage2.py), an empty "config"
    partition, and the "m4" partition holding the M4 image (cm4.m4img,
    make_m4_image.py).  The STM32MP15 boot ROM loads stage 1 into SYSRAM;
    stage 1 brings up the DDR and loads the M4 image and stage 2 into it.  The backup GPT is written at the real end of
    the card.

    Run from an elevated (Administrator) PowerShell.  Without -DiskNumber it
    lists the removable disks and stops.  The script refuses system or boot
    disks, disks that are not on a USB/SD/MMC bus, and disks over 256 GB, and
    asks you to type the disk number again before it writes.

.EXAMPLE
    .\boot\stm32mp15\tools\write_sdcard.ps1                      # list candidate disks
    .\boot\stm32mp15\tools\write_sdcard.ps1 -DiskNumber 3        # write the build\dk1-debug images
#>
param(
    [int] $DiskNumber = -1,
    [string] $Image = "$PSScriptRoot\..\..\..\build\dk1-debug\ca7_fsbl.stm32",
    [string] $Ssbl = "$PSScriptRoot\..\..\..\build\dk1-debug\ca7_core0_ddr.stage2",
    [string] $M4 = "$PSScriptRoot\..\..\..\build\dk1-debug\cm4.m4img"
)

$ErrorActionPreference = 'Stop'

$allowedBus = @('USB', 'SD', 'MMC')
# Debug probes show up as small USB disks (the ST-LINK is "MBED VFS").
$probeNames = 'MBED|STLINK|ST-LINK|DAPLINK|VFS|J-LINK'

function Test-CandidateDisk($d) {
    ($allowedBus -contains "$($d.BusType)") -and -not $d.IsSystem -and -not $d.IsBoot -and
    ($d.Size -ge 1GB) -and ($d.Size -le 256GB) -and ($d.FriendlyName -notmatch $probeNames)
}

if ($DiskNumber -lt 0) {
    "Disks that could be an SD card (USB / SD / MMC bus, 1-256 GB, not a debug probe):"
    Get-Disk | Where-Object { Test-CandidateDisk $_ } |
        Format-Table Number, FriendlyName, BusType, @{ n = 'Size (GB)'; e = { [math]::Round($_.Size / 1GB, 1) } }, PartitionStyle -AutoSize
    "Check the size and name against your card; list again with the card out if unsure."
    "Then, from an Administrator PowerShell:  .\tools\write_sdcard.ps1 -DiskNumber <Number>"
    return
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this from an Administrator PowerShell (raw disk access needs it)."
}

$disk = Get-Disk -Number $DiskNumber
if ($disk.IsSystem -or $disk.IsBoot) { throw "Disk $DiskNumber is a system or boot disk." }
if ($allowedBus -notcontains "$($disk.BusType)") { throw "Disk $DiskNumber is on a $($disk.BusType) bus, not USB/SD/MMC." }
if ($disk.FriendlyName -match $probeNames) { throw "Disk $DiskNumber ($($disk.FriendlyName)) looks like a debug probe drive." }
if ($disk.Size -lt 1GB -or $disk.Size -gt 256GB) { throw "Disk $DiskNumber is $([math]::Round($disk.Size / 1GB, 1)) GB; an SD card should be 1-256 GB." }
if ($disk.LogicalSectorSize -ne 512) { throw "Disk $DiskNumber has $($disk.LogicalSectorSize)-byte sectors; expected 512." }

$imagePath = (Resolve-Path $Image).Path
$sectors = [int64]($disk.Size / 512)

""
"About to ERASE disk $DiskNumber and write the boot image:"
"  Disk   $($disk.FriendlyName), $($disk.BusType), $([math]::Round($disk.Size / 1GB, 1)) GB, $($disk.PartitionStyle)"
"  Image  $imagePath"
if ($Ssbl) { $ssblPath = (Resolve-Path $Ssbl).Path; "  Ssbl   $ssblPath" }
if ($Ssbl -and $M4) { $m4Path = (Resolve-Path $M4).Path; "  M4     $m4Path" }
""
$answer = Read-Host "Type the disk number ($DiskNumber) to confirm, anything else to cancel"
if ($answer -ne "$DiskNumber") { "Cancelled."; return }

# Build the two regions for this card size.
$work = Join-Path ([IO.Path]::GetTempPath()) "modem_sdcard_$PID"
New-Item -ItemType Directory -Force $work | Out-Null
$head = Join-Path $work 'head.bin'
$tail = Join-Path $work 'tail.bin'
$m4Region = Join-Path $work 'm4.bin'
$ssblArgs = @()
if ($Ssbl) { $ssblArgs = @('--ssbl', $ssblPath) }
if ($m4Path) { $ssblArgs += @('--m4', $m4Path, '--m4-region', $m4Region) }
& python "$PSScriptRoot\make_sdcard.py" $imagePath @ssblArgs --sectors $sectors --head $head --tail $tail
if ($LASTEXITCODE -ne 0) { throw "make_sdcard.py failed." }

# Remove the existing partitions so Windows releases the volumes, then write
# the raw sectors.
if ($disk.PartitionStyle -ne 'RAW') {
    Clear-Disk -Number $DiskNumber -RemoveData -RemoveOEM -Confirm:$false
}

$headBytes = [IO.File]::ReadAllBytes($head)
$tailBytes = [IO.File]::ReadAllBytes($tail)
$stream = New-Object IO.FileStream("\\.\PhysicalDrive$DiskNumber", [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::ReadWrite)
try {
    $stream.Position = 0
    $stream.Write($headBytes, 0, $headBytes.Length)
    $stream.Position = ($sectors * 512) - $tailBytes.Length
    $stream.Write($tailBytes, 0, $tailBytes.Length)
    if ($m4Path) {
        # The m4 partition, past config (make_sdcard.py, M4_PARTITION).
        $m4Bytes = [IO.File]::ReadAllBytes($m4Region)
        $stream.Position = 19490 * 512
        $stream.Write($m4Bytes, 0, $m4Bytes.Length)
    }
    $stream.Flush()

    # Read back fsbl1 and compare.
    $expected = [IO.File]::ReadAllBytes($imagePath)
    $readSize = [int]([math]::Ceiling($expected.Length / 512) * 512)
    $buffer = New-Object byte[] $readSize
    $stream.Position = 34 * 512
    [void] $stream.Read($buffer, 0, $readSize)
    for ($i = 0; $i -lt $expected.Length; $i++) {
        if ($buffer[$i] -ne $expected[$i]) { throw "Read-back mismatch at byte $i of fsbl1." }
    }
}
finally {
    $stream.Close()
}

Remove-Item -Recurse -Force $work
Update-Disk -Number $DiskNumber -ErrorAction SilentlyContinue
""
"Done: disk $DiskNumber has fsbl1 and fsbl2 (read-back verified)."
"Windows may show the card as unformatted; do NOT format it.  Eject it, put"
"it in the DK1, set SW1 BOOT0 = ON and BOOT2 = ON (SD boot), and power-cycle."
