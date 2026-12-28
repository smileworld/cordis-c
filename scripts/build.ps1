param(
    [ValidateSet("Debug","Release")]
    [string]$Configuration = "Debug",
    [switch]$NoTests
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build"
New-Item -ItemType Directory -Force -Path $build | Out-Null

$vcvars = $null
$candidates = @(
    "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
)
foreach ($candidate in $candidates) {
    if (Test-Path $candidate) { $vcvars = $candidate; break }
}
if (-not $vcvars) { throw "Could not locate vcvars64.bat. Install Visual Studio Build Tools or run CMake with your own compiler." }

$opt = if ($Configuration -eq "Release") { "/O2" } else { "/Od /Zi" }
$sources = @("context.c","events.c","fiber.c","service.c","component.c") | ForEach-Object { '"' + (Join-Path $root "src\$_") + '"' }
$testSources = Get-ChildItem (Join-Path $root "tests") -Filter *.c -ErrorAction SilentlyContinue | Sort-Object Name
$testNames = @($testSources | ForEach-Object { $_.BaseName })
$exampleSources = Get-ChildItem (Join-Path $root "examples") -Filter *.c -ErrorAction SilentlyContinue

$commands = @(
    "call `"$vcvars`" >nul",
    "cd /d `"$build`"",
    "cl /nologo /std:c11 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I`"$root\include`" /I`"$root\src`" $opt /c $($sources -join ' ')"
)
if (-not $NoTests) {
    foreach ($test in $testSources) {
        $name = $test.BaseName
        $commands += "cl /nologo /std:c11 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I`"$root\include`" /I`"$root\src`" $opt /c `"$($test.FullName)`" /Fo$name.obj"
        $commands += "link /nologo /OUT:$name.exe context.obj events.obj fiber.obj service.obj component.obj $name.obj"
    }
}
foreach ($example in $exampleSources) {
    $name = $example.BaseName
    $commands += "cl /nologo /std:c11 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I`"$root\include`" /I`"$root\src`" $opt /c `"$($example.FullName)`" /Fo$name.obj"
    $commands += "link /nologo /OUT:$name.exe context.obj events.obj fiber.obj service.obj component.obj $name.obj"
}
# Stop the batch at the first failing compile/link so stale objects are never reused.
$guarded = @("setlocal")
foreach ($command in $commands) {
    $guarded += $command
    if ($command -match '^(cl|link|call) ') { $guarded += "if errorlevel 1 exit /b 1" }
}
$batch = Join-Path $build "_build.bat"
Set-Content -Path $batch -Value ($guarded -join "`r`n") -Encoding ASCII
& cmd.exe /c $batch
if ($LASTEXITCODE -ne 0) { Write-Host "Build failed."; exit $LASTEXITCODE }
if (-not $NoTests) {
    # Run every test binary; a non-zero exit (or crash) fails the build.
    foreach ($name in $testNames) {
        & (Join-Path $build "$name.exe")
        if ($LASTEXITCODE -ne 0) { Write-Host "Test failed: $name (exit $LASTEXITCODE)"; exit $LASTEXITCODE }
    }
}
Write-Host "Build succeeded ($Configuration). Output: $build"
