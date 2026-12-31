<#
.SYNOPSIS
    Universal build script for the W compiler (wc) on Windows / PowerShell.

.EXAMPLE
    .\tools\build.ps1
    .\tools\build.ps1 -Config Release -Test
    .\tools\build.ps1 -Clean -Config Debug -Test
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = "RelWithDebInfo",

    [string]$BuildDir = "build",
    [string]$Generator = "",
    [string]$Compiler = "",
    [int]$Jobs = 0,

    [switch]$Clean,
    [switch]$Test,
    [switch]$Sanitizers,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host @"
Usage: .\tools\build.ps1 [options]

Options:
  -Config <type>      Build type: Debug, Release, RelWithDebInfo (default), MinSizeRel
  -BuildDir <dir>     Build directory relative to repo root (default: build)
  -Generator <name>   Explicit CMake generator (auto-uses Ninja if available in PATH)
  -Compiler <path>    Explicit C compiler (otherwise uses CC env var or CMake default)
  -Jobs <n>           Parallel build jobs (default: auto)
  -Clean              Remove build directory before configuring
  -Test               Run the CTest suite after building
  -Sanitizers         Enable ASan/UBSan (-DWC_ENABLE_SANITIZERS=ON)
  -Help               Show this help message
"@
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $RepoRoot $BuildDir }

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Write-Error "cmake was not found in PATH. Please install CMake 4.0+ and ensure it is on your PATH."
    exit 1
}

if ($Clean -and (Test-Path $BuildPath)) {
    Write-Host "[wc] Cleaning $BuildPath..."
    Remove-Item -Recurse -Force $BuildPath
}

$CacheFile = Join-Path $BuildPath "CMakeCache.txt"
$ConfigureArgs = @("-S", $RepoRoot, "-B", $BuildPath, "-DCMAKE_BUILD_TYPE=$Config")

if ($Generator -ne "") {
    $ConfigureArgs += @("-G", $Generator)
} elseif (-not (Test-Path $CacheFile) -and (Get-Command ninja -ErrorAction SilentlyContinue)) {
    $ConfigureArgs += @("-G", "Ninja")
}

if ($Compiler -ne "") {
    $ConfigureArgs += "-DCMAKE_C_COMPILER=$Compiler"
}

if ($Sanitizers) {
    $ConfigureArgs += "-DWC_ENABLE_SANITIZERS=ON"
} else {
    $ConfigureArgs += "-DWC_ENABLE_SANITIZERS=OFF"
}

$Stopwatch = [System.Diagnostics.Stopwatch]::StartNew()

Write-Host "[wc] Configuring ($Config)..."
& cmake @ConfigureArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$BuildArgs = @("--build", $BuildPath, "--config", $Config)
if ($Jobs -gt 0) {
    $BuildArgs += @("--parallel", "$Jobs")
} else {
    $BuildArgs += "--parallel"
}

Write-Host "[wc] Building..."
& cmake @BuildArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Test) {
    if (-not (Get-Command ctest -ErrorAction SilentlyContinue)) {
        Write-Error "ctest was not found in PATH."
        exit 1
    }
    Write-Host "[wc] Running tests..."
    & ctest --test-dir $BuildPath --build-config $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$Stopwatch.Stop()
Write-Host ("[wc] Done in {0:N2}s." -f $Stopwatch.Elapsed.TotalSeconds)
