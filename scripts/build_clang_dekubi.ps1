$ErrorActionPreference = "Stop"
$root = "C:\Users\User\projects\Fritchii"
Set-Location $root

Write-Host "==> Project root: $root"
Write-Host "==> Stopping any running Dekubi/Fritchii processes..."
Stop-Process -Name "Dekubi","dekubi","yuzu","fritchii","lichii" -Force -ErrorAction SilentlyContinue

Write-Host "==> Building Dekubi with Clang-cl & Ninja (Release, test-ninja)..."
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) {
    $vcvars = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
}

$buildDir = "$root\test-ninja"
$buildCmd = "call `"$vcvars`" && cd /d `"$buildDir`" && ninja dekubi"
cmd.exe /c $buildCmd

if ($LASTEXITCODE -ne 0) {
    throw "Clang compilation failed with exit code $LASTEXITCODE"
}

Write-Host "==> Deploying updated dekubi.exe..."
$builtExe = "$buildDir\bin\dekubi.exe"

if (Test-Path $builtExe) {
    # 1. Deploy to project Dekubi_Ally
    $projectAlly = "$root\Dekubi_Ally"
    if (Test-Path $projectAlly) {
        Copy-Item $builtExe "$projectAlly\dekubi.exe" -Force
        Write-Host " [OK] Updated $projectAlly\dekubi.exe"
    }

    # 2. Deploy to Games Dekubi_Ally
    $gamesAlly = "C:\Users\User\Games\Dekubi_Ally"
    if (Test-Path $gamesAlly) {
        Copy-Item $builtExe "$gamesAlly\dekubi.exe" -Force
        Write-Host " [OK] Updated $gamesAlly\dekubi.exe"
    }

    Write-Host "==> Build complete! The updated UI and optimizations are now live in your game launcher."
} else {
    Write-Warning "dekubi.exe not found at $builtExe"
}
