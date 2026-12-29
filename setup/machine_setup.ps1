# Runs once on the phone, as SYSTEM, while Windows sets itself up (unattend.xml, "specialize"), before there is any user.
# Log: C:\woa-alioth\setup\machine_setup.log
$ErrorActionPreference = 'Continue'; $kit = Split-Path $PSScriptRoot; $log = "$PSScriptRoot\machine_setup.log"
function Say($s) { "$(Get-Date -Format 's') $s" | Out-File $log -Append -Encoding utf8 }

# 1. trust the certificates this kit was signed with
foreach ($c in @('Root', 'f3_test.cer'), @('TrustedPublisher', 'f3_test.cer'), @('Root', 'f3_halext.cer')) {
    certutil.exe -addstore -f $c[0] "$PSScriptRoot\$($c[1])" | Out-Null; Say "certificate $($c[1]) in $($c[0]): $LASTEXITCODE"
}

# 2. the drivers that compete with one of Windows' own (and the file filter f3sector, which belongs to no device).
#    Windows rates a package when it is added: before step 1 ours would count as unsigned and lose, now the better match wins. (3010 = done, needs the restart that follows anyway)
foreach ($i in Get-ChildItem "$kit\drivers_phone" -Recurse -Filter *.inf | Sort-Object FullName) {
    pnputil.exe /add-driver $i.FullName /install | Out-Null; Say "driver $($i.Name): $LASTEXITCODE"
}

#    Before the restart that follows: what the speaker amplifiers need (the driver reads it when it starts).
foreach ($l in & { try { & "$PSScriptRoot\speaker_protection.ps1" } catch { "speaker protection: $($_.Exception.Message)" } }) { Say $l }

# 3. hibernation crashes on this phone (docs\STATUS.md); also turns Fast Startup off
powercfg.exe /hibernate off; Say "hibernation off: $LASTEXITCODE"

# 4. for every account made from now on: the touch keyboard appears when a text field is tapped, in desktop mode too, and
#    has its taskbar button. 2 = always, also with a keyboard attached (1 = only without). Settings can change it later.
reg.exe load HKU\WoaDefault "$env:SystemDrive\Users\Default\NTUSER.DAT" | Out-Null
if ($LASTEXITCODE) { Say "default profile not loaded: $LASTEXITCODE" } else {
    foreach ($v in @('TouchKeyboardTapInvoke', 2), @('EnableDesktopModeAutoInvoke', 1), @('TipbandDesiredVisibility', 1)) {
        reg.exe add 'HKU\WoaDefault\SOFTWARE\Microsoft\TabletTip\1.7' /v $v[0] /t REG_DWORD /d $v[1] /f | Out-Null; Say "$($v[0]) = $($v[1]): $LASTEXITCODE"
    }
    reg.exe unload HKU\WoaDefault | Out-Null; Say "default profile saved: $LASTEXITCODE"
}
exit 0
