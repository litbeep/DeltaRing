# Writes deltaring.txt, the signed list of a release's files (release/common/Manifest.h reads it).
#   pwsh tools/release/sign.ps1 -Dir FOLDER -Version 0.1.0      the private key comes from the variable DELTARING_SIGNING_KEY
param([Parameter(Mandatory)] [string]$Dir, [Parameter(Mandatory)] [string]$Version, [string]$PublicKeyHeader = "$PSScriptRoot/../../release/common/PublicKey.h")
$ErrorActionPreference = 'Stop'
if ($Version -notmatch '^\d{1,5}\.\d{1,5}\.\d{1,5}$') { throw "Not a version: $Version" }
if (-not $env:DELTARING_SIGNING_KEY) { throw 'DELTARING_SIGNING_KEY is empty.' }

$body = "deltaring 1`nversion $Version`n"
foreach ($name in 'WTSAPI32.dll', 'DeltaRing.dll') {
    $file = Get-Item (Join-Path $Dir $name)
    $hash = (Get-FileHash $file -Algorithm SHA256).Hash.ToLowerInvariant()
    $body += "file $name $($file.Length) $hash`n"
}
$data = [Text.Encoding]::ASCII.GetBytes($body)

$key = [Security.Cryptography.ECDsa]::Create()
$key.ImportPkcs8PrivateKey([Convert]::FromBase64String($env:DELTARING_SIGNING_KEY.Trim()), [ref]$null)
$signature = $key.SignData($data, [Security.Cryptography.HashAlgorithmName]::SHA256)

# The players' copies check with the key in the header. A release they would refuse must fail here.
$block = [regex]::Match([IO.File]::ReadAllText($PublicKeyHeader), '(?s)// BEGIN PRODUCTION KEY(.*?)// END PRODUCTION KEY').Groups[1].Value
$public = [byte[]]([regex]::Matches($block, '0x([0-9a-fA-F]{2})') | ForEach-Object { [Convert]::ToByte($_.Groups[1].Value, 16) })
if ($public.Length -ne 64) { throw 'No public key in the header.' }
$check = [Security.Cryptography.ECParameters]::new()
$check.Curve = [Security.Cryptography.ECCurve+NamedCurves]::nistP256
$check.Q = [Security.Cryptography.ECPoint]@{ X = $public[0..31]; Y = $public[32..63] }
if (-not [Security.Cryptography.ECDsa]::Create($check).VerifyData($data, $signature, [Security.Cryptography.HashAlgorithmName]::SHA256)) {
    throw 'The signing key does not belong to the public key in the header.'
}

$out = [Text.Encoding]::ASCII.GetBytes("signature $([Convert]::ToBase64String($signature))`n") + $data
[IO.File]::WriteAllBytes((Join-Path $Dir 'deltaring.txt'), [byte[]]$out)
Write-Output "deltaring.txt for $Version signed and checked"
