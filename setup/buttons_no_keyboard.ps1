# Windows only pops up the touch keyboard when it sees no physical keyboard, and the phone's volume/power buttons announce
# themselves as one (HID\ConvertedDevice&Col01). This puts the driver-less f3btnkbd.inf on that collection; the buttons
# themselves keep working through the other collections.
param([string]$Inf = (Join-Path $PSScriptRoot '..\drivers\f3btnkbd\f3btnkbd.inf'))
$Inf = (Resolve-Path $Inf).Path
pnputil /add-driver $Inf | Out-Null
Add-Type -Namespace Woa -Name NewDev -MemberDefinition @'
[DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string hwid, string inf, uint flags, out bool reboot);
'@
$reboot = $false
$ok = [Woa.NewDev]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, 'HID\ConvertedDevice&Col01', $Inf, 1, [ref]$reboot)
"buttons are no keyboard any more: $ok (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()), restart needed: $reboot)"
