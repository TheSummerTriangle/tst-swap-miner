# SPDX-License-Identifier: GPL-3.0-or-later
param(
  [Parameter(ValueFromRemainingArguments = $true)]
  [string[]]$Arguments
)
$ErrorActionPreference = "Stop"
$env:PYTHONDONTWRITEBYTECODE = "1"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$Py = Get-Command python -ErrorAction SilentlyContinue
if (-not $Py) { $Py = Get-Command python3 -ErrorAction SilentlyContinue }
if (-not $Py) { throw "python3 is required" }
& $Py.Source (Join-Path $Root "tools\verify-release.py") @Arguments
exit $LASTEXITCODE
