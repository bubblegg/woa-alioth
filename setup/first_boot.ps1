# Sets the sound formats, the one thing a driver package cannot do. Runs as SYSTEM at every start (task "WoaAliothSetup",
# created by unattend.xml) until they are right, then removes the task. Log: C:\woa-alioth\setup\first_boot.log
#   first_boot.ps1 -Check     changes nothing: shows the formats and every device with a problem (for problem reports)
param([switch]$Check, [string]$Dir = $PSScriptRoot, [int]$MaxPasses = 5, [int]$WaitSeconds = 150)
$ErrorActionPreference = 'Continue'; $log = Join-Path $Dir 'first_boot.log'; $me = [IO.Path]::Combine($Dir, 'audio_format.ps1')
function Say($s) { if ($Check) { $s } else { "$(Get-Date -Format 's') $s" | Tee-Object -FilePath $log -Append } }

if ($Check) {
    Say "Windows build $([Environment]::OSVersion.Version.Build)"; & $me -Check
    Get-PnpDevice -PresentOnly | Where-Object { $_.Problem -notin 'CM_PROB_NONE', 0 } | ForEach-Object { Say "device problem: $($_.InstanceId) $($_.FriendlyName): $($_.Problem)" }
    return
}
$k = [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SOFTWARE\WoaAlioth'); $pass = [int]$k.GetValue('Pass', 0) + 1; $k.SetValue('Pass', $pass, 'DWord'); $k.Close()
Say "pass $pass"
# the audio devices appear one after the other once the audio DSP runs
$end = (Get-Date).AddSeconds($WaitSeconds)
do { Start-Sleep 10; $r = @(& $me -Check) } while ($r -match 'not there yet' -and (Get-Date) -lt $end)
if ($r -match 'would set') { & $me | ForEach-Object { Say $_ }; Start-Sleep 3; $r = @(& $me -Check) }
$r | ForEach-Object { Say $_ }
$finished = -not ($r -match 'not there yet|would set')
if ($finished -or $pass -ge $MaxPasses) {
    Say $(if ($finished) { 'finished' } else { "stopped after $pass passes, the sound is not complete" })
    Unregister-ScheduledTask -TaskName WoaAliothSetup -Confirm:$false
} else { Say 'restarting'; shutdown.exe /r /t 5 }
