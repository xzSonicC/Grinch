# Run from a Visual Studio x64 developer shell with Java 21 available.
param(
  [string]$Configuration = "Release",
  [string]$Target = "",
  [string]$BuildDirectory = "",
  [switch]$Fabric
)
$ErrorActionPreference = "Stop"

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
  throw "Open an x64 Native Tools or Developer PowerShell for Visual Studio, then run this script again."
}

function Find-BuildTool([string]$Name, [string]$VisualStudioPath) {
  $tool = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($tool) { return $tool.Source }
  if ($env:VSINSTALLDIR) {
    $bundled = Join-Path $env:VSINSTALLDIR "Common7\IDE\CommonExtensions\Microsoft\CMake\$VisualStudioPath"
    if (Test-Path -LiteralPath $bundled) { return $bundled }
  }
  throw "Could not find $Name. Install it or add it to PATH."
}

$cmake = Find-BuildTool "cmake.exe" "CMake\bin\cmake.exe"
$ninja = Find-BuildTool "ninja.exe" "Ninja\ninja.exe"

if (-not $BuildDirectory) {
  $BuildDirectory = if ($Fabric) { "build-fabric-release" } else { "build-release" }
}
$build = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDirectory)
$fabricFlag = if ($Fabric) { "ON" } else { "OFF" }
& $cmake -S $PSScriptRoot -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_BUILD_TYPE=$Configuration" "-DGRINCH_BUILD_FABRIC=$fabricFlag"
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed ($LASTEXITCODE)." }

$buildArgs = @("--build", $build)
if ($Target) { $buildArgs += @("--target", $Target) }
& $cmake @buildArgs
if ($LASTEXITCODE -ne 0) { throw "Grinch build failed ($LASTEXITCODE)." }

Write-Host "Grinch build complete in $build"
