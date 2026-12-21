# SPDX-License-Identifier: GPL-3.0-or-later
# Native Windows x64 release build orchestration for DIST-001.
# Requires a Visual Studio x64 developer prompt (MSVC 19.52+), CUDA 13.5
# toolkit (CUDA_PATH), CMake, Python 3, zstd and a writable C:\tst-ship-v1.
param(
  [string]$ReleaseDir = ""
)
$ErrorActionPreference = "Stop"
$env:PYTHONDONTWRITEBYTECODE = "1"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $Root
$Epoch = if ($env:SOURCE_DATE_EPOCH) { $env:SOURCE_DATE_EPOCH } else { "1733961600" }
$Dist = if ($ReleaseDir) { $ReleaseDir } else { Join-Path $Root "dist" }
if (Test-Path $Dist) { throw "output directory already exists: $Dist" }
$Py = Get-Command python -ErrorAction SilentlyContinue
if (-not $Py) { $Py = Get-Command python3 -ErrorAction SilentlyContinue }
if (-not $Py) { throw "python3 is required" }
$ArchiveRoot = ""
if (-not (Test-Path (Join-Path $Root ".git")) -and (Test-Path (Join-Path (Split-Path $Root -Parent) "MANIFEST.json"))) {
  $ArchiveRoot = (Resolve-Path (Split-Path $Root -Parent)).Path
}
if ($ArchiveRoot) {
  $archiveManifest = Get-Content -LiteralPath (Join-Path $ArchiveRoot "MANIFEST.json") -Raw -Encoding UTF8 | ConvertFrom-Json
  $SourceCommit = [string]$archiveManifest.source_commit
} else {
  if ($env:TST_ALLOW_DIRTY -ne "1") {
    $status = git status --porcelain --untracked-files=no
    if ($status) { throw "tracked source tree is dirty; commit or set TST_ALLOW_DIRTY=1" }
  }
  $SourceCommit = (git rev-parse HEAD).Trim()
}
$ShortCommit = $SourceCommit.Substring(0, 7)
foreach ($tool in @("cmake", "cl.exe", "zstd")) {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "required tool missing from PATH: $tool" }
}
if (-not $env:CUDA_PATH) { throw "CUDA_PATH must point to the pinned CUDA 13.5 toolkit" }
$Work = Join-Path ([System.IO.Path]::GetTempPath()) ("tst-dist-work-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $Work | Out-Null
try {
  $TariDir = Join-Path $Work "tari-r39d"
  $WorkspaceDir = Join-Path $Work "ws-source"
  if ($ArchiveRoot) {
    Write-Host "[1/5] verifying bundled corresponding-source archive inventory"
    & $Py.Source (Join-Path $Root "tools\verify-source-archive.py") --extracted-root $ArchiveRoot --json-out (Join-Path $Work "source-verify.json")
    if ($LASTEXITCODE) { throw "bundled corresponding-source archive verification failed" }
    $TariDir = Join-Path $ArchiveRoot "third_party-derived\tari-r39d"
    $WorkspaceDir = Join-Path $ArchiveRoot "workspace\rp023-base"
    & $Py.Source (Join-Path $Root "research\x10.17-relay\cuda\stage_inputs.py") --repo $Root --verify-tari $TariDir | Out-Null
    if ($LASTEXITCODE) { throw "bundled TARI verification failed" }
    & $Py.Source (Join-Path $Root "research\x10.17-relay\cuda\stage_inputs.py") --repo $Root --verify-workspace $WorkspaceDir --workspace-overlay-v2 final | Out-Null
    if ($LASTEXITCODE) { throw "bundled workspace verification failed" }
  } else {
    Write-Host "[1/5] staging pinned public inputs (TARI upstream + patches, workspace)"
    $stageArgs = @(
      (Join-Path $Root "research\x10.17-relay\cuda\stage_inputs.py"),
      "--repo", $Root,
      "--tari-out", $TariDir,
      "--workspace-out", $WorkspaceDir,
      "--json-out", (Join-Path $Work "inputs.json")
    )
    if ($env:TST_TARI_CACHE_DIR) { $stageArgs += @("--tari-cache", $env:TST_TARI_CACHE_DIR) }
    if ($env:TST_TARI_UPSTREAM_DIR) { $stageArgs += @("--upstream-dir", $env:TST_TARI_UPSTREAM_DIR) }
    & $Py.Source @stageArgs
    if ($LASTEXITCODE) { throw "input staging failed" }
  }

  Write-Host "[2/5] building CPU-only combined CLI (tst-cli.exe) from fixed staging path"
  $Stage = "C:\tst-ship-v1"
  if (Test-Path $Stage) { throw "staging directory already exists: $Stage" }
  $CliBuild = Join-Path $Work "cli-cpu"
  $StageCreated = $false
  try {
    New-Item -ItemType Directory -Path $Stage | Out-Null
    $StageCreated = $true
    $CliSource = Join-Path $Stage "cli-source"
    & robocopy $Root $CliSource /E /XD .git dist out build build-windows-cpu build-sentinel build-sentinel-sanitize __pycache__ /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "CLI source staging copy failed" }
    & cmake -S $CliSource -B $CliBuild -A x64 -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=OFF "-DTST_BUILD_IDENTITY=$ShortCommit"
    if ($LASTEXITCODE) { throw "CLI configure failed" }
    & cmake --build $CliBuild --config Release --target tst-cli --parallel 2
    if ($LASTEXITCODE) { throw "CLI build failed" }
    $Cli = Get-ChildItem -Path $CliBuild -Recurse -Filter "tst-cli.exe" | Select-Object -First 1
    if (-not $Cli) { throw "tst-cli.exe was not produced" }
  }
  finally {
    if ($StageCreated -and (Test-Path $Stage)) { Remove-Item -Recurse -Force $Stage }
  }

  $Out = Join-Path $Work "out"
  New-Item -ItemType Directory -Path $Out | Out-Null
  $Ship = Join-Path $Root "research\x10.17-relay\cuda\ship_build.py"
  $Tari = $TariDir
  Write-Host "[3/5] building Track A reference, 12G pool and 8G pool solvers"
  function Invoke-Ship([string[]]$ModeArgs, [string]$OutDir, [string]$Label) {
    $shipArgs = @($Ship, "--tari", $Tari, "--ws", $WorkspaceDir,
      "--out", $OutDir, "--source-commit", $SourceCommit) + $ModeArgs
    if ($env:TST_TARI_CACHE_DIR) { $shipArgs += @("--tari-cache", $env:TST_TARI_CACHE_DIR) }
    & $Py.Source @shipArgs
    if ($LASTEXITCODE) { throw "$Label solver build failed" }
  }
  Invoke-Ship @() (Join-Path $Out "reference") "reference"
  Invoke-Ship @("--pool") (Join-Path $Out "pool12") "12G pool"
  Invoke-Ship @("--mem8-pool") (Join-Path $Out "pool8") "8G pool"

  Write-Host "[4/5] packaging deterministic Windows x64 ZIP"
  New-Item -ItemType Directory -Path $Dist | Out-Null
  $pkgArgs = @(
    (Join-Path $Root "research\x10.17-relay\cuda\ship_package.py"),
    "--reference", (Join-Path $Out "reference"),
    "--pool12", (Join-Path $Out "pool12"),
    "--pool8", (Join-Path $Out "pool8"),
    "--cli", $Cli.FullName,
    "--output", (Join-Path $Dist "tst-swap-miner-win64.zip")
  )
  if ($env:TST_PREVIOUS_WIN_ZIP) { $pkgArgs += @("--previous-zip", $env:TST_PREVIOUS_WIN_ZIP) }
  if ($env:TST_SWAP_BASELINE_ZIP) { $pkgArgs += @("--swap-baseline-zip", $env:TST_SWAP_BASELINE_ZIP) }
  & $Py.Source @pkgArgs
  if ($LASTEXITCODE) { throw "Windows packaging failed" }

  Write-Host "[4b/5] verifying recovery and VRAM feature markers in packaged Windows binaries"
  & $Py.Source (Join-Path $Root "tools\verify-release-features.py") `
    --windows-package (Join-Path $Dist "tst-swap-miner-win64.zip") `
    --json (Join-Path $Dist "feature-marker-verification-windows.json")
  if ($LASTEXITCODE) { throw "Windows package feature marker verification failed" }

  Write-Host "[5/5] writing corresponding-source archive and checksums"
  if ($ArchiveRoot) {
    if (Test-Path (Join-Path $ArchiveRoot "tst-miner-corresponding-source.tar.zst")) {
      Copy-Item (Join-Path $ArchiveRoot "tst-miner-corresponding-source.tar.zst") (Join-Path $Dist "tst-miner-corresponding-source.tar.zst")
    } else {
      & $Py.Source (Join-Path $Root "tools\repack-source-archive.py") --extracted-root $ArchiveRoot --output (Join-Path $Dist "tst-miner-corresponding-source.tar.zst")
      if ($LASTEXITCODE) { throw "corresponding-source repack failed" }
    }
    Copy-Item (Join-Path $ArchiveRoot "MANIFEST.json") (Join-Path $Dist "corresponding-source.manifest.json")
  } else {
    & $Py.Source (Join-Path $Root "tools\make_source_archive.py") `
      --repo $Root --tari $Tari --workspace $WorkspaceDir `
      --output (Join-Path $Dist "tst-miner-corresponding-source.tar.zst") `
      --manifest-output (Join-Path $Dist "corresponding-source.manifest.json") `
      --source-date-epoch $Epoch
    if ($LASTEXITCODE) { throw "corresponding-source archive failed" }
  }
  & $Py.Source (Join-Path $Root "tools\verify-source-archive.py") `
    --archive (Join-Path $Dist "tst-miner-corresponding-source.tar.zst") `
    --manifest (Join-Path $Dist "corresponding-source.manifest.json") `
    --json-out (Join-Path $Dist "source-archive-verification.json")
  if ($LASTEXITCODE) { throw "corresponding-source archive verification failed" }
  & $Py.Source (Join-Path $Root "tools\dist_checksums.py") $Dist
  if ($LASTEXITCODE) { throw "dist checksum generation failed" }
  Write-Host "Release outputs written to $Dist"
  Get-ChildItem -Path $Dist | Format-Table Name, Length
}
finally {
  if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
}
