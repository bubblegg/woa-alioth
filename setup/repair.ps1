# Checks whether the setup of this kit is complete on the phone, and does the steps that were skipped.
# Runs ON THE PHONE as administrator, from any folder that holds the whole kit (normally C:\woa-alioth):
#   check.bat  = repair.ps1 -Check     changes nothing
#   repair.bat = repair.ps1            repairs; restart afterwards
# Each run writes its own report next to this script (check_... or repair_<date>.txt). It does not restart by itself.
param([switch]$Check)
$ErrorActionPreference = 'Continue'; $kit = Split-Path $PSScriptRoot; $sys = "$env:SystemRoot\System32"
$report = Join-Path $PSScriptRoot "$(if ($Check) { 'check' } else { 'repair' })_$(Get-Date -Format 'yyyyMMdd_HHmmss').txt"
function Say($s) { $s; "$s" | Out-File $report -Append -Encoding utf8 }
function Test($ok, $s) { if (-not $ok) { $script:open++ }; Say "$(if ($ok) { 'ok     ' } else { 'NOT OK ' })$s" }

# --- only on this phone, only with a complete kit ---
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Start it as administrator.' }
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw "This is not the phone ($env:PROCESSOR_ARCHITECTURE)." }
foreach ($id in 'ACPI\QCOM2575\*', 'ACPI\VEN_QCOM&DEV_253A*') { if (-not (Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue)) { throw 'USB-C controller or GPU of the Poco F3 not found: wrong phone, or started with another boot.img.' } }
foreach ($p in 'drivers', 'drivers_phone', 'setup\fastRPC', 'setup\cs35l41', 'setup\f3_test.cer', 'setup\f3_halext.cer', 'setup\machine_setup.ps1') { if (-not (Test-Path "$kit\$p")) { throw "The kit is not complete: $kit\$p is missing." } }

$rpc = "$sys\drivers\DriverData\Qualcomm\fastRPC"        # what the sensor DSP reads from Windows, see prepare_windows.ps1
# devices for which Windows has a driver of its own, which wins if ours was added before its certificate was trusted
$rivals = @(
    @{ Name = 'USB-C';                 Id = 'ACPI\QCOM2575';                            Inf = "$kit\drivers_phone\f3typec\f3typec.inf" },
    @{ Name = 'buttons (no keyboard)'; Id = 'HID\ConvertedDevice&Col01';                Inf = "$kit\drivers_phone\f3btnkbd\f3btnkbd.inf" },
    @{ Name = 'graphics';              Id = 'ACPI\VEN_QCOM&DEV_253A&SUBSYS_MTP08250';   Inf = "$kit\drivers_phone\gpu\qcdx8250.inf" })
function Get-Hash($f) { (Get-FileHash -LiteralPath $f -ErrorAction SilentlyContinue).Hash }
function Get-Rival($r) { @(Get-PnpDevice -InstanceId "$($r.Id)*" -PresentOnly -ErrorAction SilentlyContinue) }
function Test-Ours($dev, $inf) {
    $o = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue).Data
    [bool]$o -and (Get-Hash "$env:SystemRoot\INF\$o") -eq (Get-Hash $inf)
}
function Get-UrsKeys { @(Get-PnpDevice -InstanceId 'ACPI\QCOM258B\*' -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object { "HKLM:\SYSTEM\CurrentControlSet\Enum\$($_.InstanceId)\Device Parameters" }) }
function Get-SensorFiles { Get-ChildItem "$PSScriptRoot\fastRPC" -Recurse -File | ForEach-Object { @{ From = $_.FullName; To = Join-Path $rpc $_.FullName.Substring("$PSScriptRoot\fastRPC".Length + 1) } } }

# the kit's packages in Windows' driver store: Missing = not there, Other = only another version is there
function Get-Packages {
    $store = Get-ChildItem "$sys\DriverStore\FileRepository" -Directory; $r = @{ Missing = @(); Other = @(); Count = 0 }
    foreach ($g in Get-ChildItem "$kit\drivers", "$kit\drivers_phone" -Recurse -Filter *.inf | Group-Object Name) {
        $have = @($store | Where-Object { $_.Name -like "$($g.Name)_*" } | ForEach-Object { Get-Hash "$($_.FullName)\$($g.Name)" })
        $ours = @($g.Group | ForEach-Object { Get-Hash $_.FullName }); $strange = @($have | Where-Object { $_ -notin $ours }).Count
        foreach ($i in $g.Group) { $r.Count++; if ((Get-Hash $i.FullName) -notin $have) { if ($strange) { $r.Other += $i } else { $r.Missing += $i } } }
    }
    $r
}

function Show-State {
    $script:open = 0
    Say "Windows build $([Environment]::OSVersion.Version.Build), running for $([int](([Environment]::TickCount -band 0x7FFFFFFF) / 60000)) minutes"
    $p = Get-Packages
    Test (-not $p.Missing.Count) "driver packages: $($p.Missing.Count) of $($p.Count) missing $(($p.Missing | ForEach-Object { $_.Directory.Name }) -join ', ')"
    Test (-not $p.Other.Count) "driver packages of another version: $($p.Other.Count) $(($p.Other | ForEach-Object { $_.Directory.Name }) -join ', ')"
    $f = @(Get-SensorFiles); $miss = @($f | Where-Object { -not (Test-Path -LiteralPath $_.To) }).Count
    Test (-not $miss) "sensor files: $miss of $($f.Count) missing$(if ($miss) { ' (this gives blue screen 0x14B about 20 minutes after each start)' })"
    $acl = (Test-Path $rpc) -and @((Get-Acl $rpc).GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]) | Where-Object { $_.IdentityReference.Value -eq 'S-1-5-19' }).Count
    Test $acl 'sensor files: the sensor service may write there'
    Say "       files the sensor DSP wrote itself: $(@(Get-ChildItem "$rpc\persist" -Recurse -File -ErrorAction SilentlyContinue | Where-Object Name -ne 'keep.txt').Count) (well over 100 once the sensors run)"
    foreach ($s in 'Root', 'TrustedPublisher') {
        $t = (New-Object Security.Cryptography.X509Certificates.X509Certificate2 "$PSScriptRoot\f3_test.cer").Thumbprint; Test (Test-Path "Cert:\LocalMachine\$s\$t") "certificate in $s"
    }
    foreach ($r in $rivals) { $d = Get-Rival $r; $bad = @($d | Where-Object { -not (Test-Ours $_ $r.Inf) }).Count; Test ($d.Count -and -not $bad) "driver for $($r.Name): $($d.Count) device(s), $bad with another driver" }
    $n = @(Get-ChildItem "$sys\drivers\DriverData\f3proj\cs35l41" -ErrorAction SilentlyContinue).Count; Test ($n -eq 5) "speaker protection: $n of 5 files (5 = with this phone's calibration)"
    Test ((Get-Service f3sector -ErrorAction SilentlyContinue).Status -eq 'Running') 'file filter for old games (f3sector) is running'
    foreach ($k in Get-UrsKeys) { $m = (Get-ItemProperty $k -ErrorAction SilentlyContinue).RoleSwitchMode; Test ($m -eq 3) "USB role setting: $m (3 = follows the cable)" }
    Test ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Power' -ErrorAction SilentlyContinue).HibernateEnabled -eq [int](Test-Path 'HKLM:\HARDWARE\ACPI\FACS')) 'hibernation is on with the new boot.img, off with an older one'
    Test ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power' -ErrorAction SilentlyContinue).HiberbootEnabled -eq 0) 'Fast Startup is off'
    foreach ($l in & "$PSScriptRoot\audio_format.ps1" -Check) { Test ($l -notmatch 'would set|not there yet') $l.Trim() }
    Say '-- devices with a problem (several are normal, see docs\INSTALL.md)'
    Get-PnpDevice -PresentOnly | Where-Object { $_.Problem -notin 'CM_PROB_NONE', 0 -and $_.InstanceId -notmatch '^(BTH|SWD)' } | ForEach-Object { Say "       $(($_.InstanceId -split '\\')[0..1] -join '\') | $($_.FriendlyName) | $($_.Problem)" }
    Say '-- latest blue screens'
    Get-ChildItem "$env:SystemRoot\Minidump" -Filter *.dmp -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 8 | ForEach-Object {
        try { $h = New-Object byte[] 64; $s = [IO.File]::OpenRead($_.FullName); try { [void]$s.Read($h, 0, 64) } finally { $s.Close() }; Say ('       {0}  0x{1:X}  {2}' -f $_.LastWriteTime.ToString('s'), [BitConverter]::ToUInt32($h, 0x38), $_.Name) } catch { Say "       $($_.Name): $($_.Exception.Message)" }
    }
    Say "== $(if ($script:open) { "$script:open point(s) not in order" } else { 'the setup is complete' })"
}

Say "== state at $(Get-Date -Format 's')"; Show-State
if (-not $Check) {
    $p = Get-Packages
    if (@($p.Other | Where-Object { $_.FullName -like "$kit\drivers\*" }).Count) { Say 'STOP, nothing changed: this Windows was set up with another version of the kit. Parts of two kits do not fit together. Use the repair.bat of that kit, or install Windows again with this one.'; "Report: $report"; exit 1 }
    Say '== repair'
    robocopy.exe "$PSScriptRoot\fastRPC" $rpc /E /NFL /NDL /NJH /NJS /NP | Out-Null; Say "sensor files: $LASTEXITCODE (below 8 = done)"
    icacls.exe $rpc /grant '*S-1-5-19:(OI)(CI)M' /T /Q | Out-Null; Say "sensor file permissions: $LASTEXITCODE (0 = done)"
    & "$PSScriptRoot\machine_setup.ps1"; Say 'certificates, drivers_phone, hibernation, touch keyboard: see machine_setup.log'
    foreach ($i in $p.Missing | Where-Object { $_.FullName -like "$kit\drivers\*" }) { pnputil.exe /add-driver $i.FullName /install | Out-Null; Say "missing package $($i.Directory.Name): $LASTEXITCODE (0, 259 or 3010 = done)" }
    # Windows keeps the rating a package got when it was first added, so an early one still loses: choose ours directly
    Add-Type -Namespace Woa -Name NewDev -MemberDefinition '[DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string id, string inf, uint flags, out bool reboot);'
    foreach ($r in $rivals) {
        if (@(Get-Rival $r | Where-Object { -not (Test-Ours $_ $r.Inf) }).Count) {
            $b = $false; $ok = [Woa.NewDev]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, $r.Id, $r.Inf, 1, [ref]$b); Say "driver for $($r.Name) chosen: $ok, error $(if ($ok) { 0 } else { [Runtime.InteropServices.Marshal]::GetLastWin32Error() })"
        }
    }
    foreach ($k in Get-UrsKeys) { if ((Get-ItemProperty $k -ErrorAction SilentlyContinue).RoleSwitchMode -ne 3) { New-ItemProperty $k -Name RoleSwitchMode -Value 3 -PropertyType DWord -Force | Out-Null; Say 'USB role: follows the cable' } }
    & "$PSScriptRoot\audio_format.ps1" | ForEach-Object { Say $_ }
    Say '== state after the repair (the sensors and some drivers need the restart)'; Show-State
    'Restart the phone now (Start > Power > Restart). If it does not come back to Windows by itself:  fastboot boot boot.img'
}
"Report: $report"
