# Finishes the setup on the phone. Runs as SYSTEM at every start (task "WoaAliothSetup", created by unattend.xml) until
# nothing is left to change, then removes the task. Several passes are needed: the audio devices only appear one after
# the other, once the previous one has its settings. Log: C:\woa-alioth\setup\first_boot.log
#   first_boot.ps1 -Check     only reports what would change (writes nothing, needs an administrator)
param([switch]$Check, [string]$Dir = $PSScriptRoot, [int]$MaxPasses = 8)
$ErrorActionPreference = 'Continue'
$hklm = [Microsoft.Win32.Registry]::LocalMachine; $script:changed = 0; $script:reboot = $false; $script:missing = @()
$log = Join-Path $Dir 'first_boot.log'
function Say($s) { if ($Check) { $s } else { "$(Get-Date -Format 's') $s" | Tee-Object -FilePath $log -Append } }

# sets one registry value if it differs; $root = opened base key
function Set-Value($base, $path, $name, $value, $kind) {
    $k = $base.OpenSubKey($path); $old = if ($k) { $k.GetValue($name, $null, 'DoNotExpandEnvironmentNames') }; if ($k) { $k.Close() }
    if ($null -ne $old -and "$old" -eq "$value") { return }
    $script:changed++; if ($Check) { "  would set $path : $name = $value (now: $old)"; return }
    $k = $base.CreateSubKey($path); $k.SetValue($name, $value, $kind); $k.Close()
}
function Get-Dword([string]$s) { [BitConverter]::ToInt32([BitConverter]::GetBytes([uint32]$(if ($s -match '^0x') { [Convert]::ToUInt32($s, 16) } else { $s })), 0) }
function Get-Instances($hwid, $which) {
    $k = $hklm.OpenSubKey("SYSTEM\CurrentControlSet\Enum\$hwid"); if (-not $k) { return }
    $k.GetSubKeyNames() | Where-Object { $which -eq '*' -or $_ -match $which } | ForEach-Object { "SYSTEM\CurrentControlSet\Enum\$hwid\$_" }; $k.Close()
}

if (-not $Check) {
    $pk = $hklm.CreateSubKey('SOFTWARE\WoaAlioth'); $pass = [int]$pk.GetValue('Pass', 0) + 1; $pk.SetValue('Pass', $pass, 'DWord'); $pk.Close()
    Say "pass $pass"; Start-Sleep 45      # let the devices of this start appear
}

# 0. devices that Windows gave another driver than ours
foreach ($l in & "$Dir\own_drivers.ps1" -Check:$Check) { $script:changed++; Say $l }

# 1. device settings: the audio table first, then our corrections on top
$want = [ordered]@{}
$aud = 'AUDD\VEN_QCOM&DEV_252C&SUBSYS_MTP08250'
$files = @(Get-Content "$Dir\audio_values.txt" | Where-Object { $_ } | ForEach-Object { $p, $n, $t, $v = $_.Split('|', 4); , @($aud, '*', $p, $n, $t, $v) }) +
         @(Get-Content "$Dir\settings.txt" | Where-Object { $_ -and $_ -notmatch '^#' } | ForEach-Object { $d, $w, $p, $n, $v = $_.Split('|', 5); , @($d, $w, $p, $n, 'D', $v) })
foreach ($e in $files) { $want["$($e[0])|$($e[2])|$($e[3])".ToLower()] = $e }
$inst = @{}; $done = @{}
foreach ($e in $want.Values) {
    $id = "$($e[0])|$($e[1])"; if (-not $inst.ContainsKey($id)) { $inst[$id] = @(Get-Instances $e[0] $e[1]); if (-not $inst[$id]) { $script:missing += $e[0] } }
    foreach ($i in $inst[$id]) {
        $path = "$i\Device Parameters" + $(if ($e[2]) { "\$($e[2])" }); $done[$e[0]]++
        if ($e[4] -eq 'D') { Set-Value $hklm $path $e[3] (Get-Dword $e[5]) 'DWord' } else { Set-Value $hklm $path $e[3] $e[5] 'String' }
    }
}
foreach ($d in $done.Keys) { Say "checked $($done[$d]) values of $d" }
$script:missing = @($script:missing | Sort-Object -Unique); if ($script:missing) { Say "not there yet: $($script:missing -join ', ')" }

#    a DSP problem must not take Windows down with it
foreach ($v in "IsBugCheckEnabled", "Force9fBugcheck") { Set-Value $hklm "SYSTEM\CurrentControlSet\Services\qcsubsys\Parameters" $v 0 "DWord" }

# 2. always-on timer (HAL extension): needed for the deep CPU idle states
$dll = "$env:SystemRoot\System32\HalExtQCTimer.dll"
if (-not (Test-Path $dll)) { $script:changed++; if ($Check) { '  would copy HalExtQCTimer.dll' } else { Copy-Item "$Dir\HalExtQCTimer.dll" $dll } }
Set-Value $hklm 'SYSTEM\CurrentControlSet\Control\OSExtensionDatabase\VEN_QCOM&DEV_100A' 'HALExtension' '\SystemRoot\System32\HalExtQCTimer.dll' 'String'
# 3. USB-C: role follows the cable
Set-Value $hklm 'SYSTEM\CurrentControlSet\Control\USB' 'OsDefaultRoleSwitchMode' 1 'DWord'
# 4. sensor DSP files; its host process runs as LOCAL SERVICE and writes below persist\
$rpc = "$env:SystemRoot\System32\drivers\DriverData\Qualcomm\fastRPC"; $n = 0
foreach ($f in Get-ChildItem "$Dir\fastRPC" -Recurse -File | Where-Object Name -ne 'keep.txt') {
    $t = $rpc + $f.FullName.Substring("$Dir\fastRPC".Length)
    if ((Test-Path $t) -and (Get-FileHash $t).Hash -eq (Get-FileHash $f.FullName).Hash) { continue }
    $n++; if (-not $Check) { New-Item -ItemType Directory -Force (Split-Path $t) | Out-Null; Copy-Item $f.FullName $t -Force }
}
if ($n) { $script:changed++; Say "sensor files: $n $(if ($Check) { 'would be ' })copied" }
if (-not $Check) { New-Item -ItemType Directory -Force "$rpc\persist\sensors\registry\registry" | Out-Null; icacls (Split-Path $rpc) /grant '*S-1-5-19:(OI)(CI)M' /T /Q | Out-Null }
# 5. the audio RPC daemon is not used on this phone
foreach ($i in Get-PnpDevice -InstanceId 'ACPI\QCOM2582\*' -ErrorAction SilentlyContinue | Where-Object { $_.Problem -ne 'CM_PROB_DISABLED' }) {
    $script:changed++; if ($Check) { "  would disable $($i.InstanceId)" } else { pnputil /disable-device $i.InstanceId | Out-Null }
}

# 6. touch keyboard pops up when a text field is tapped
#    a) the phone's buttons look like a physical keyboard to Windows: give that part of them no driver (f3btnkbd)
$kb = @(Get-PnpDevice -InstanceId 'HID\ConvertedDevice&Col01\*' -PresentOnly -ErrorAction SilentlyContinue | Where-Object Class -eq 'Keyboard')
if ($kb.Count) { $script:changed++; if ($Check) { "  would take $($kb.Count) button keyboard(s) away" } else { & "$Dir\buttons_no_keyboard.ps1" -Inf "$Dir\..\drivers\f3btnkbd\f3btnkbd.inf" | ForEach-Object { Say $_ } } }
#    b) show it in desktop mode too, plus its taskbar button; 2 = always, also with a keyboard attached (1 = only without)
$tip = 'SOFTWARE\Microsoft\TabletTip\1.7'; $vals = @{ TouchKeyboardTapInvoke = 2; EnableDesktopModeAutoInvoke = 1; TipbandDesiredVisibility = 1 }
$users = [Microsoft.Win32.Registry]::Users
$first = $Check -or $pass -eq 1           # only once: later it is the user's choice in Settings
if ($first) {
    foreach ($sid in $users.GetSubKeyNames() | Where-Object { $_ -match '^S-1-5-21-[\d-]+$' }) { foreach ($v in $vals.Keys) { Set-Value $users "$sid\$tip" $v $vals[$v] 'DWord' } }
    if (-not $Check) {                    # accounts created later
        reg.exe load HKU\WoaDefault "$env:SystemDrive\Users\Default\NTUSER.DAT" | Out-Null
        if ($LASTEXITCODE -eq 0) { foreach ($v in $vals.Keys) { reg.exe add "HKU\WoaDefault\$tip" /v $v /t REG_DWORD /d $vals[$v] /f | Out-Null }; reg.exe unload HKU\WoaDefault | Out-Null }
        powercfg.exe /hibernate off       # hibernation crashes on this phone (docs\STATUS.md)
    }
}

# 7. speaker and earpiece formats (once their endpoints exist)
$fmt = & "$Dir\audio_format.ps1" -Check:$Check; $fmt | ForEach-Object { Say $_ }

if ($Check) { "$($script:changed) change(s) needed"; return }
$hklm.OpenSubKey('SYSTEM').Flush()
$finished = -not $script:changed -and -not $script:missing
if ($finished -or $pass -ge $MaxPasses) {
    Say $(if ($finished) { 'finished' } else { "stopped after $pass passes, still missing: $($script:missing -join ', ')" })
    Unregister-ScheduledTask -TaskName WoaAliothSetup -Confirm:$false
} else { Say "$($script:changed) change(s), restarting"; shutdown.exe /r /t 5 }
