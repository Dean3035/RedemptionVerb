[CmdletBinding()]
param(
    [ValidateSet("phase0", "v0.1", "v0.2", "v0.3", "v1.0")]
    [string]$Stage = "phase0",

    [switch]$Deploy,

    [string]$DeployDir = "",

    [switch]$Reconfigure
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$buildDir    = Join-Path $projectRoot "build"
$qaOutDir    = Join-Path $buildDir "qa_out"

function Find-Executable {
    param(
        [string]$Name,
        [string[]]$FallbackPaths
    )
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }
    foreach ($pattern in $FallbackPaths) {
        $matches = Get-ChildItem -Path $pattern -ErrorAction SilentlyContinue | Sort-Object FullName -Descending
        foreach ($m in $matches) {
            if (Test-Path $m.FullName) {
                return $m.FullName
            }
        }
    }
    throw "Required tool '$Name' was not found. Checked PATH and fallback locations."
}

function Find-QaPython {
    $candidates = @()
    $cmdPy = Get-Command python -ErrorAction SilentlyContinue
    if ($cmdPy) { $candidates += $cmdPy.Source }
    $candidates += "C:\Python315\python.exe"
    $candidates += (Join-Path $env:USERPROFILE "miniconda3\python.exe")

    $checked = @{}
    foreach ($py in $candidates) {
        if (-not $py -or $checked.ContainsKey($py)) { continue }
        $checked[$py] = $true
        if (-not (Test-Path $py)) { continue }
        & $py -c "import numpy, matplotlib" 2>$null
        if ($LASTEXITCODE -eq 0) {
            return $py
        }
    }
    throw "No Python interpreter with both 'numpy' and 'matplotlib' was found."
}

function Import-Msvc2022Env {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) {
        Write-Host "[Env] MSVC cl.exe already present in session."
        return
    }

    $vcvarsCandidates = @(
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )

    $vcvars = $null
    foreach ($c in $vcvarsCandidates) {
        if (Test-Path $c) {
            $vcvars = $c
            break
        }
    }

    if (-not $vcvars) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        if (Test-Path $vswhere) {
            $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            if ($installPath) {
                $candidate = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
                if (Test-Path $candidate) { $vcvars = $candidate }
            }
        }
    }

    if (-not $vcvars) {
        throw "Could not locate Visual Studio 2022 vcvars64.bat."
    }

    Write-Host "[Env] Loading VS 2022 x64 MSVC 14.44 environment from: $vcvars"
    $envLines = cmd.exe /c "`"$vcvars`" -vcvars_ver=14.44 >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0) {
        # Fallback to default VS 2022 toolset if exact 14.44 specifier fails
        $envLines = cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
        if ($LASTEXITCODE -ne 0) {
            throw "Failed to initialize MSVC x64 environment via vcvars64.bat."
        }
    }

    foreach ($line in $envLines) {
        $eqIdx = $line.IndexOf('=')
        if ($eqIdx -gt 0) {
            $k = $line.Substring(0, $eqIdx)
            $v = $line.Substring($eqIdx + 1)
            [Environment]::SetEnvironmentVariable($k, $v, "Process")
        }
    }
}

Write-Host "================================================================="
Write-Host " RedemptionVerb Build & Offline QA  |  Stage: $Stage  |  Deploy: $Deploy"
Write-Host "================================================================="

$cmakeExe = Find-Executable -Name "cmake" -FallbackPaths @(
    (Join-Path $env:APPDATA "Python\Python*\Scripts\cmake.exe"),
    "C:\Program Files\CMake\bin\cmake.exe",
    (Join-Path $env:USERPROFILE "miniconda3\Scripts\cmake.exe")
)
$ninjaExe = Find-Executable -Name "ninja" -FallbackPaths @(
    (Join-Path $env:USERPROFILE "miniconda3\Scripts\ninja.exe"),
    (Join-Path $env:APPDATA "Python\Python*\Scripts\ninja.exe")
)
$pythonExe = Find-QaPython

Write-Host "[Tool] CMake  : $cmakeExe"
Write-Host "[Tool] Ninja  : $ninjaExe"
Write-Host "[Tool] Python : $pythonExe"

Import-Msvc2022Env

function Sync-NinjaMsvcDepsPrefix {
    param([string]$BuildDirectory)
    $rulesPath = Join-Path $BuildDirectory "CMakeFiles\rules.ninja"
    if (-not (Test-Path $rulesPath)) { return }
    # CMake 4.x on Chinese Windows can double-encode localized /showIncludes prefix in rules.ninja,
    # while Chinese MSVC cl.exe emits CP936 bytes over pipes. Replace the msvc_deps_prefix line
    # with exact system ANSI bytes so Ninja tracks every .h dependency and hides /showIncludes spam.
    $rawBytes = [System.IO.File]::ReadAllBytes($rulesPath)
    $ascii    = [System.Text.Encoding]::ASCII.GetString($rawBytes)
    $key      = "msvc_deps_prefix = "
    $idx      = $ascii.IndexOf($key)
    if ($idx -lt 0) { return }
    $eolIdx   = $ascii.IndexOf("`n", $idx)
    if ($eolIdx -lt 0) { return }

    # Our targets pass /utf-8 to MSVC, so cl.exe emits /showIncludes in UTF-8, while CMake
    # probed cl.exe without /utf-8 and wrote mojibake bytes into rules.ninja. Aligning the
    # prefix line to exact UTF-8 bytes restores 100% accurate Ninja header dependency tracking.
    $zhPrefixStr = $key + [char]0x6CE8 + [char]0x610F + ": " + [char]0x5305 + [char]0x542B + [char]0x6587 + [char]0x4EF6 + ":  "
    $targetLine  = [System.Text.Encoding]::UTF8.GetBytes($zhPrefixStr + "`r`n")
    $existingLen = ($eolIdx + 1) - $idx

    # Only rewrite if bytes differ
    $same = ($existingLen -eq $targetLine.Length)
    if ($same) {
        for ($j = 0; $j -lt $targetLine.Length; $j++) {
            if ($rawBytes[$idx + $j] -ne $targetLine[$j]) { $same = $false; break }
        }
    }
    if (-not $same) {
        $ms = New-Object System.IO.MemoryStream
        $ms.Write($rawBytes, 0, $idx)
        $ms.Write($targetLine, 0, $targetLine.Length)
        $tailStart = $eolIdx + 1
        $ms.Write($rawBytes, $tailStart, $rawBytes.Length - $tailStart)
        [System.IO.File]::WriteAllBytes($rulesPath, $ms.ToArray())
        $ms.Dispose()
    }
}

# Ensure cmake and ninja directories are visible to child processes
$extraDirs = @(
    (Split-Path -Parent $cmakeExe),
    (Split-Path -Parent $ninjaExe)
)
$env:PATH = (($extraDirs -join ';') + ';' + $env:PATH)

# 1. CMake Configure (when needed, CMakeLists.txt changed, or explicitly requested)
$ninjaFile   = Join-Path $buildDir "build.ninja"
$cmakeLists  = Join-Path $projectRoot "CMakeLists.txt"
$needsConfig = $Reconfigure -or (-not (Test-Path $ninjaFile)) -or ((Get-Item $cmakeLists).LastWriteTime -gt (Get-Item $ninjaFile).LastWriteTime)
if ($needsConfig) {
    Write-Host ""
    Write-Host "[Step 1/4] Configuring CMake (Ninja / Release)..."
    & $cmakeExe -S $projectRoot -B $buildDir -G Ninja `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_MAKE_PROGRAM="$ninjaExe"
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed with exit code $LASTEXITCODE"
    }
} else {
    Write-Host ""
    Write-Host "[Step 1/4] Build directory already configured; using incremental Ninja build."
}

# 2. Build Release VST3 + Offline Test Executable (COPY_PLUGIN_AFTER_BUILD is FALSE)
Sync-NinjaMsvcDepsPrefix -BuildDirectory $buildDir
Write-Host ""
Write-Host "[Step 2/4] Building RedemptionVerb_VST3 and RedemptionVerbTests (Release)..."
& $cmakeExe --build $buildDir --config Release --target RedemptionVerb_VST3 RedemptionVerbTests
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

$vst3Candidates = @(
    (Join-Path $buildDir "RedemptionVerb_artefacts\Release\VST3\RedemptionVerb.vst3"),
    (Join-Path $buildDir "RedemptionVerb_artefacts\VST3\RedemptionVerb.vst3")
)
$builtVst3 = $vst3Candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $builtVst3) {
    throw "Built VST3 bundle not found under $buildDir\RedemptionVerb_artefacts"
}

$testExeCandidates = @(
    (Join-Path $buildDir "RedemptionVerbTests_artefacts\Release\RedemptionVerbTests.exe"),
    (Join-Path $buildDir "RedemptionVerbTests_artefacts\RedemptionVerbTests.exe")
)
$testExe = $testExeCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $testExe) {
    throw "Built RedemptionVerbTests.exe not found under $buildDir\RedemptionVerbTests_artefacts"
}

Write-Host "[Artefact] VST3  : $builtVst3"
Write-Host "[Artefact] Tests : $testExe"

# 3. Run Offline C++ DSP Unit Tests (purge stale WAVs for current stage first to prevent zombie-file false positives!)
Write-Host ""
Write-Host "[Step 3/4] Running RedemptionVerbTests.exe --stage $Stage ..."
New-Item -ItemType Directory -Force -Path $qaOutDir | Out-Null
$stagePrefixMap = @{
    "phase0" = "phase0_*.wav"
    "v0.1"   = "v01_*.wav"
    "v0.2"   = "v02_*.wav"
    "v0.3"   = "v03_*.wav"
    "v1.0"   = "v10_*.wav"
}
if ($stagePrefixMap.ContainsKey($Stage)) {
    Get-ChildItem -Path $qaOutDir -Filter $stagePrefixMap[$Stage] -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
}
& $testExe --stage $Stage --out-dir $qaOutDir
if ($LASTEXITCODE -ne 0) {
    throw "RedemptionVerbTests.exe failed with exit code $LASTEXITCODE"
}

# 4. Run Python QA Analyzer (numpy + matplotlib only)
Write-Host ""
Write-Host "[Step 4/4] Running tools/qa_analyze.py --stage $Stage ..."
$analyzeScript = Join-Path $projectRoot "tools\qa_analyze.py"
& $pythonExe $analyzeScript --stage $Stage --out-dir $qaOutDir
if ($LASTEXITCODE -ne 0) {
    throw "qa_analyze.py failed with exit code $LASTEXITCODE"
}

# Optional explicit -Deploy (Decoupled from daily build; zero UAC)
if ($Deploy) {
    Write-Host ""
    Write-Host "[Deploy] Explicit -Deploy requested."
    $systemVst3 = "C:\Program Files\Common Files\VST3"
    $userVst3   = Join-Path $env:LOCALAPPDATA "Programs\Common\VST3"

    # Phase 0 Ableton Live 12 verified: Live 12 scans C:\Program Files\Common Files\VST3
    # (and this machine already grants user write access there -> zero UAC).
    $targetRoot = if ($DeployDir) {
        $DeployDir
    } elseif (Test-Path $systemVst3) {
        $systemVst3
    } else {
        $userVst3
    }

    New-Item -ItemType Directory -Force -Path $targetRoot | Out-Null
    $targetBundle = Join-Path $targetRoot "RedemptionVerb.vst3"

    # Check DLL lock before replacing (common if Ableton Live still holds an instance open)
    $existingBinary = Join-Path $targetBundle "Contents\x86_64-win\RedemptionVerb.vst3"
    if (Test-Path $existingBinary) {
        try {
            $fs = [System.IO.File]::Open($existingBinary, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
            $fs.Close()
        } catch {
            throw "Cannot overwrite '$existingBinary' because it is locked by a host process (e.g. Ableton Live). Remove RedemptionVerb from all DAW tracks first, then retry -Deploy."
        }
    }

    if (Test-Path $targetBundle) {
        Remove-Item -Recurse -Force $targetBundle
    }
    Copy-Item -Recurse -Force $builtVst3 $targetBundle

    $deployedBinary = Join-Path $targetBundle "Contents\x86_64-win\RedemptionVerb.vst3"
    if (-not (Test-Path $deployedBinary)) {
        throw "Deployment verification failed: missing '$deployedBinary'"
    }
    $info = Get-Item $deployedBinary
    Write-Host "[Deploy] Deployed successfully (Zero-UAC):"
    Write-Host "         Bundle : $targetBundle"
    Write-Host "         Binary : $($info.Length) bytes @ $($info.LastWriteTime)"
} else {
    Write-Host ""
    Write-Host "[Info] Build & Offline QA only (no VST3 folder modified; zero UAC)."
    Write-Host "       To deploy for Ableton Live 12 milestone verification, run:"
    Write-Host "       powershell -ExecutionPolicy Bypass -File tools\build_and_test.ps1 -Stage $Stage -Deploy"
}

$stopwatch.Stop()
Write-Host ""
Write-Host ("=================================================================")
Write-Host (" SUCCESS | Stage={0} | Elapsed={1:N2}s" -f $Stage, $stopwatch.Elapsed.TotalSeconds)
Write-Host ("=================================================================")
