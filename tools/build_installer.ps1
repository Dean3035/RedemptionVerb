[CmdletBinding()]
param(
    [switch]$Rebuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$cmakeLists  = Join-Path $projectRoot "CMakeLists.txt"
$issPath     = Join-Path $projectRoot "installer\RedemptionVerb.iss"
$islPath     = Join-Path $projectRoot "installer\ChineseSimplified.isl"
$infoPath    = Join-Path $projectRoot "installer\InfoBefore.txt"
$distDir     = Join-Path $projectRoot "dist"
$vst3Dir     = Join-Path $projectRoot "build\RedemptionVerb_artefacts\Release\VST3\RedemptionVerb.vst3"

# 1. Extract version from CMakeLists.txt
$cmakeText = Get-Content -Path $cmakeLists -Raw -Encoding UTF8
$verMatch  = [regex]::Match($cmakeText, 'project\s*\(\s*RedemptionVerb\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)')
if (-not $verMatch.Success) {
    throw "Could not parse project VERSION from $cmakeLists"
}
$appVersion = $verMatch.Groups[1].Value

# 2. Optionally rebuild Release VST3 + run v1.0 QA first
if ($Rebuild -or -not (Test-Path (Join-Path $vst3Dir "Contents\x86_64-win\RedemptionVerb.vst3"))) {
    Write-Host "[Installer] Building & verifying RedemptionVerb v$appVersion first..."
    & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "build_and_test.ps1") -Stage v1.0
    if ($LASTEXITCODE -ne 0) {
        throw "build_and_test.ps1 failed with exit code $LASTEXITCODE"
    }
}

# 3. Locate Inno Setup 6 ISCC.exe
$isccCandidates = @(
    (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe"),
    "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
    "C:\Program Files\Inno Setup 6\ISCC.exe"
)
$cmdIscc = Get-Command "ISCC.exe" -ErrorAction SilentlyContinue
if ($cmdIscc) { $isccCandidates = @($cmdIscc.Source) + $isccCandidates }

$isccExe = $isccCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $isccExe) {
    throw "Inno Setup 6 (ISCC.exe) not found. Install via: winget install --id JRSoftware.InnoSetup --scope user"
}

# 4. Ensure UTF-8 with BOM on .iss, .isl and InfoBefore.txt so Inno Setup 6 renders Simplified Chinese cleanly
$utf8Bom = New-Object System.Text.UTF8Encoding($true)
foreach ($f in @($issPath, $islPath, $infoPath)) {
    if (Test-Path $f) {
        $bytes = [System.IO.File]::ReadAllBytes($f)
        $hasBom = ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)
        if (-not $hasBom) {
            $text = [System.Text.Encoding]::UTF8.GetString($bytes)
            [System.IO.File]::WriteAllText($f, $text, $utf8Bom)
        }
    }
}

New-Item -ItemType Directory -Force -Path $distDir | Out-Null

Write-Host "================================================================="
Write-Host " Building RedemptionVerb v$appVersion Windows x64 Installer"
Write-Host "================================================================="
Write-Host "[Tool] ISCC   : $isccExe"
Write-Host "[Src ] VST3   : $vst3Dir"
Write-Host "[Out ] Dist   : $distDir"

& $isccExe "/DMyAppVersion=$appVersion" "/DMyVst3SourceDir=$vst3Dir" "/DMyOutputDir=$distDir" $issPath
if ($LASTEXITCODE -ne 0) {
    throw "ISCC.exe failed with exit code $LASTEXITCODE"
}

$outExe = Join-Path $distDir "RedemptionVerb_v${appVersion}_Win64_Setup.exe"
if (-not (Test-Path $outExe)) {
    throw "Expected installer executable not found: $outExe"
}

$info = Get-Item $outExe
$hash = (Get-FileHash -Path $outExe -Algorithm SHA256).Hash
Write-Host ""
Write-Host "================================================================="
Write-Host " INSTALLER READY"
Write-Host " File   : $($info.FullName)"
Write-Host (" Size   : {0:N2} MB ({1:N0} bytes)" -f ($info.Length / 1MB), $info.Length)
Write-Host " SHA256 : $hash"
Write-Host "================================================================="
