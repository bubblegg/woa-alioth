# Runs on the PC (as administrator): puts the kit into a freshly applied Windows 11 ARM64 on the phone.
#   prepare_windows.ps1 -Windows W: -Esp S:
# W: = the phone's Windows partition with install.wim already applied, S: = its EFI partition (both through mass storage).
# It only writes to these two drives. See docs\INSTALL.md for the steps before and after.
param([Parameter(Mandatory)][ValidatePattern('^[A-Za-z]:$')][string]$Windows, [Parameter(Mandatory)][ValidatePattern('^[A-Za-z]:$')][string]$Esp)
$ErrorActionPreference = 'Stop'
$kit = Split-Path $PSScriptRoot
if ($Windows -eq $env:SystemDrive -or $Esp -eq $env:SystemDrive) { throw 'That is this PC, not the phone.' }
$nt = "$Windows\Windows\System32\ntoskrnl.exe"
if (-not (Test-Path $nt)) { throw "$Windows has no Windows on it" }
$b = [IO.File]::ReadAllBytes($nt); if ([BitConverter]::ToUInt16($b, [BitConverter]::ToInt32($b, 60) + 4) -ne 0xAA64) { throw "$Windows is not an ARM64 Windows" }
$v = (Get-Item $nt).VersionInfo.FileBuildPart; if ($v -lt 26100) { Write-Warning "build $v found: the graphics drivers need Windows 11 24H2 (26100) or newer, some 32-bit programs can hang the GPU here (docs\STATUS.md)" } elseif ($v -ne 26300) { Write-Warning "build $v found: the drivers are in use with 26300 (Windows 11 26H2), other builds are untested (docs\STATUS.md)" }
"Phone drives: Windows $((Get-Volume $Windows[0]).FileSystemLabel) $Windows, EFI $Esp"

& dism.exe /English "/Image:$Windows\" /Add-Driver "/Driver:$kit\drivers" /Recurse /ForceUnsigned
if ($LASTEXITCODE) { throw "DISM failed ($LASTEXITCODE), see C:\Windows\Logs\DISM\dism.log" }
robocopy.exe $kit "$Windows\woa-alioth" /E /XF boot.img /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw 'copying the kit failed' }
New-Item -ItemType Directory -Force "$Windows\Windows\Panther" | Out-Null
Copy-Item "$PSScriptRoot\unattend.xml" "$Windows\Windows\Panther\unattend.xml" -Force
# files the sensor DSP opens on the phone. They must be there before its first start; its host runs as LOCAL SERVICE and writes below persist\
$rpc = "$Windows\Windows\System32\drivers\DriverData\Qualcomm\fastRPC"
robocopy.exe "$PSScriptRoot\fastRPC" $rpc /E /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw 'copying the sensor files failed' }
icacls.exe $rpc /grant '*S-1-5-19:(OI)(CI)M' /T /Q | Out-Null; if ($LASTEXITCODE) { throw 'permissions of the sensor files failed' }

& bcdboot.exe "$Windows\Windows" /s $Esp /f UEFI | Out-Null; if ($LASTEXITCODE) { throw 'bcdboot failed' }
$bcd = "$Esp\EFI\Microsoft\Boot\BCD"
foreach ($o in 'testsigning on', 'nointegritychecks on', 'recoveryenabled no', 'bootstatuspolicy ignoreallfailures') {
    & bcdedit.exe /store $bcd /set '{default}' $o.Split(' ')[0] $o.Split(' ')[1] | Out-Null; if ($LASTEXITCODE) { throw "bcdedit $o failed" }
}
'Done. Eject both drives, put the phone in fastboot and start it with:  fastboot boot boot.img'
