# Prints a version's section of CHANGELOG.md, without its heading: the change notes of the release. Fails when there is none.
#   ./tools/release/notes.ps1 -Version 0.3.0
param([Parameter(Mandatory)] [string]$Version)
$ErrorActionPreference = 'Stop'
$text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot '..\..\CHANGELOG.md')) -replace "`r`n", "`n"
$found = [regex]::Match($text, "(?ms)^## $([regex]::Escape($Version))[ \t]*\n(.*?)(?=^## |\z)")
$notes = $found.Groups[1].Value.Trim()
if (-not $notes) { throw "CHANGELOG.md has no notes for $Version" }
$notes
