# Makes the key that signs releases. Run it once, in PowerShell 7, after the GitHub environment "release" exists:
#   pwsh tools/release/new_key.ps1 -Backup D:\safe\deltaring_signing_key.txt
# The private half goes to the environment's secret DELTARING_SIGNING_KEY and to the backup file, never to the screen.
# The public half goes into release/common/PublicKey.h, which has to be committed before the first release.
# A new key locks out every installed copy: their players have to run the new Setup once.
param([Parameter(Mandatory)] [string]$Backup, [string]$Repo = 'litbeep/DeltaRing', [switch]$Force)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$header = "$root/release/common/PublicKey.h"
$Backup = [IO.Path]::GetFullPath($Backup, $PWD.Path)
if ($Backup.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw 'Keep the backup outside the repository.' }
if (Test-Path $Backup) { throw "$Backup already exists." }

$text = [IO.File]::ReadAllText($header)
$pattern = '(?s)(// BEGIN PRODUCTION KEY\r?\n).*?(\r?\n[ \t]*// END PRODUCTION KEY)'
$found = [regex]::Match($text, $pattern)
if (-not $found.Success) { throw "No production key block in $header" }
if ($found.Value -match '0x(?!00)[0-9a-fA-F]{2}' -and -not $Force) { throw 'There is a key already. -Force replaces it and locks out every installed copy.' }

$key = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
$private = [Convert]::ToBase64String($key.ExportPkcs8PrivateKey())
$q = $key.ExportParameters($false).Q
$bytes = [byte[]]($q.X + $q.Y)
$lines = for ($i = 0; $i -lt 64; $i += 16) { '        ' + (($bytes[$i..($i + 15)] | ForEach-Object { '0x{0:x2},' -f $_ }) -join ' ') }

[IO.File]::WriteAllText($Backup, $private)
$private | gh secret set DELTARING_SIGNING_KEY --env release --repo $Repo
if ($LASTEXITCODE -ne 0) { Remove-Item $Backup; throw 'GitHub did not take the secret; nothing was changed.' }
$new = $found.Groups[1].Value + ($lines -join "`n") + $found.Groups[2].Value
[IO.File]::WriteAllText($header, $text.Replace($found.Value, $new))
Write-Output "Done. Commit release/common/PublicKey.h, and keep $Backup somewhere safe and offline."
