# Creates your own test-signing certificates (current user, private keys stay on this PC) and writes signing\:
#   thumbprint.txt / f3_test.cer            drivers and catalogs
#   halext_thumbprint.txt / f3_halext.cer   HalExtQCTimer.dll (needs the HAL extension usage 1.3.6.1.4.1.311.61.5.1)
# The phone trusts only the two .cer files, which the kit copies along. Never share the private keys.
$ErrorActionPreference = 'Stop'
$d = Join-Path (Split-Path $PSScriptRoot) 'signing'
if (Test-Path "$d\thumbprint.txt") { throw "$d already has certificates" }
New-Item -ItemType Directory -Force $d | Out-Null
function New-Cert($subject, $eku, $name, $cer) {
    $c = New-SelfSignedCertificate -Type Custom -Subject "CN=$subject" -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 `
        -NotAfter (Get-Date).AddYears(10) -CertStoreLocation Cert:\CurrentUser\My -TextExtension @("2.5.29.37={text}$eku", '2.5.29.19={text}')
    [IO.File]::WriteAllText("$d\$name", $c.Thumbprint); Export-Certificate -Cert $c -FilePath "$d\$cer" | Out-Null; "$subject  $($c.Thumbprint)"
}
New-Cert 'WoA alioth test signing' '1.3.6.1.5.5.7.3.3' 'thumbprint.txt' 'f3_test.cer'
New-Cert 'WoA alioth HAL extension test signing' '1.3.6.1.5.5.7.3.3,1.3.6.1.4.1.311.61.5.1' 'halext_thumbprint.txt' 'f3_halext.cer'
