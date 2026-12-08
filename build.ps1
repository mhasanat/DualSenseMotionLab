param([string]$Ucrt64, [switch]$SquatOnly, [switch]$Test)

$ErrorActionPreference = 'Stop'
if (!$Ucrt64) { $Ucrt64 = Join-Path "$env:SystemDrive\" 'msys64\ucrt64' }
$ucrtBin = Join-Path $Ucrt64 'bin'
$compiler = Join-Path $ucrtBin 'gcc.exe'
$runtimeDlls = @('SDL3.dll', 'libiconv-2.dll')
$runtimeSources = $runtimeDlls | ForEach-Object { Join-Path $ucrtBin $_ }
$include = Join-Path $Ucrt64 'include'
$library = Join-Path $Ucrt64 'lib'
$build = Join-Path $PSScriptRoot 'build'

foreach ($dependency in @($compiler, (Join-Path $library 'libSDL3.dll.a')) + $runtimeSources) {
    if (-not (Test-Path -LiteralPath $dependency -PathType Leaf)) {
        throw "Missing $dependency. Install the MSYS2 UCRT64 GCC and SDL3 packages or set -Ucrt64."
    }
}

New-Item -Path $build -ItemType Directory -Force | Out-Null
$flags = @('-std=c17', '-O2', '-Wall', '-Wextra', '-Wconversion', '-Wshadow', '-Wpedantic', '-Wformat=2')

function Build-LabTarget($Name, $Files, [switch]$Gui) {
    $target = Join-Path $build $Name
    $sources = $Files | ForEach-Object { Join-Path $PSScriptRoot "src\$_" }
    $targetFlags = @()
    if ($Gui) { $targetFlags += '-mwindows' }
    & $compiler @flags @targetFlags -I $include -L $library @sources -lSDL3 -o $target
    if ($LASTEXITCODE -ne 0) { throw "GCC could not build $Name (exit $LASTEXITCODE)." }
    Write-Output $target
}

foreach ($source in $runtimeSources) {
    $destination = Join-Path $build (Split-Path -Leaf $source)
    if (!(Test-Path -LiteralPath $destination) -or (Get-FileHash -LiteralPath $source).Hash -ne (Get-FileHash -LiteralPath $destination).Hash) {
        Copy-Item -LiteralPath $source -Destination $destination -Force
    }
}
$previousPath = $env:Path
try {
    # GCC's compiler and linker subprocesses need the UCRT64 DLLs.
    $env:Path = "$ucrtBin;$previousPath"
    if (!$SquatOnly) {
        Build-LabTarget 'DualSenseMotionLab.exe' @('capture.c', 'guide.c', 'recording.c', 'device.c')
    }
    Build-LabTarget 'SquatCounter.exe' @('squat_counter.c', 'squat_detector.c', 'squat_leg.c', 'recomp_keys.c', 'recording.c', 'device.c') -Gui

    if ($Test) {
        $detector = Join-Path $PSScriptRoot 'src\squat_detector.c'
        $leg = Join-Path $PSScriptRoot 'src\squat_leg.c'
        $tests = Join-Path $PSScriptRoot 'tests\squat_detector_test.c'
        $binary = Join-Path $build 'squat_detector_test.exe'
        & $compiler @flags -Werror -I (Join-Path $PSScriptRoot 'src') $detector $leg $tests -o $binary
        if ($LASTEXITCODE -ne 0) { throw "Could not build squat detector tests." }
        & $binary
        if ($LASTEXITCODE -ne 0) { throw "Squat detector tests failed." }
    }
} finally {
    $env:Path = $previousPath
}
