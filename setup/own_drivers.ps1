# Windows chooses the drivers before our certificate is trusted, so a driver of its own (or none) can end up on a device
# that needs ours. This puts ours on them. Called by first_boot.ps1; prints one line per device it had to change.
#   own_drivers.ps1 -Check     only reports
param([switch]$Check, [string]$Drivers = (Join-Path (Split-Path $PSScriptRoot) 'drivers'))
$want = @(@('ACPI\QCOM2575', 'f3typec', 'f3typec\f3typec.inf', 'USB-C port'),
          @('ACPI\VEN_QCOM&DEV_253A&SUBSYS_MTP08250', 'QCDX', 'gpu\qcdx8250.inf', 'graphics'))
$enum = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM\CurrentControlSet\Enum\ACPI')
foreach ($w in $want) {
    $id, $svc, $inf, $what = $w; $now = @()
    foreach ($d in $enum.GetSubKeyNames() | Where-Object { "ACPI\$_" -eq $id -or "ACPI\$_".StartsWith("$id&") }) {
        foreach ($i in $enum.OpenSubKey($d).GetSubKeyNames()) { $now += "$($enum.OpenSubKey("$d\$i").GetValue('Service'))" }
    }
    if (-not $now.Count -or -not @($now | Where-Object { $_ -ne $svc }).Count) { continue }
    if ($Check) { "  would install our driver for the $what (now: $($now -join ', '))"; continue }
    if (-not ('Woa.NewDev' -as [type])) {
        Add-Type -Namespace Woa -Name NewDev -MemberDefinition @'
[DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string hwid, string inf, uint flags, out bool reboot);
'@
    }
    $p = (Resolve-Path (Join-Path $Drivers $inf)).Path; pnputil /add-driver $p | Out-Null; $re = $false
    $ok = [Woa.NewDev]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, $id, $p, 1, [ref]$re)
    $e = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
    "our driver for the $what (before: $($now -join ', ')): $(if ($ok) { 'installed' } else { "failed, error $e" })"
}
