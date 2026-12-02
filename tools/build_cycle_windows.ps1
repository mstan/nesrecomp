# Shared cycle build for game repositories. Does not launch the game.
param(
    [Parameter(Mandatory)][string]$ProjectRoot,
    [Parameter(Mandatory)][string]$Rom,
    [string]$BuildDir = 'build_release',
    [string]$EngineRoot,
    [string]$RecompUi,
    [string[]]$CMakeArgs = @(),
    [int]$Jobs = 4,
    [string]$Generator,
    # Empty: the engine default (NATIVE).
    [ValidateSet('', 'LLE', 'HLE', 'FRAME', 'NATIVE')][string]$PpuImplementation = '',
    # quick (default): fast day-to-day build; release: full optimization (cmake/NesBuildProfile.cmake).
    [ValidateSet('quick', 'release')][string]$BuildProfile = 'quick',
    # MinGW: GCC + Ninja (NESRECOMP_MINGW_BIN, else C:\msys64\mingw64\bin, else
    # gcc.exe on PATH); MSVC: Visual Studio. Empty: an existing tree keeps the
    # toolchain it was configured with; a fresh tree uses MinGW when installed.
    [ValidateSet('', 'MinGW', 'MSVC')][string]$Toolchain = ''
)
$ErrorActionPreference = 'Stop'
$ProjectRoot = (Resolve-Path -LiteralPath $ProjectRoot).Path
$Rom = (Resolve-Path -LiteralPath $Rom).Path
if (-not $EngineRoot) { $EngineRoot = Split-Path -Parent $PSScriptRoot }
$build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $ProjectRoot $BuildDir }
$cacheFile=Join-Path $build 'CMakeCache.txt'
$cachedText = if (Test-Path -LiteralPath $cacheFile) { Get-Content -LiteralPath $cacheFile -Raw } else { '' }
function Get-CachedValue([string]$Name) {
    $match=[regex]::Match($cachedText,'(?m)^'+[regex]::Escape($Name)+':[^=]*=(.*?)\r?$')
    if ($match.Success) { return $match.Groups[1].Value }
    return ''
}
function Find-MinGW {
    $candidates = @()
    if ($env:NESRECOMP_MINGW_BIN) { $candidates += $env:NESRECOMP_MINGW_BIN }
    $candidates += 'C:\msys64\mingw64\bin'
    $gcc = Get-Command gcc.exe -ErrorAction SilentlyContinue
    if ($gcc) { $candidates += Split-Path -Parent $gcc.Source }
    foreach ($candidate in $candidates) {
        $missing = @('gcc.exe','g++.exe','ninja.exe' | Where-Object { -not (Test-Path -LiteralPath (Join-Path $candidate $_)) })
        if ($missing.Count -eq 0) { return $candidate }
    }
    return ''
}
$cachedGenerator = Get-CachedValue 'CMAKE_GENERATOR'
$cachedToolchain = ''
if ($cachedText) {
    $cachedToolchain = if ((Get-CachedValue 'CMAKE_C_COMPILER') -match '(?i)[/\\]([\w.-]+-)?gcc(\.exe)?$') { 'MinGW' } else { 'MSVC' }
}
if (-not $Toolchain) {
    $Toolchain = if ($cachedToolchain) { $cachedToolchain } elseif (Find-MinGW) { 'MinGW' } else { 'MSVC' }
}
if ($cachedToolchain -and $cachedToolchain -ne $Toolchain) {
    throw "$build was configured with $cachedToolchain ($cachedGenerator); use a fresh -BuildDir for $Toolchain."
}
$compilerArgs = @()
$mingw = ''
if ($Toolchain -eq 'MinGW') {
    $mingw = Find-MinGW
    if (-not $mingw) { throw 'MinGW (gcc.exe, g++.exe, ninja.exe) was not found: install MSYS2 mingw-w64-x86_64-toolchain and ninja, or set NESRECOMP_MINGW_BIN.' }
    # The compiler, its runtime DLLs and the build tools for this process and its children.
    $env:PATH = "$mingw;$env:PATH"
    if (-not $Generator) { $Generator = 'Ninja' }
    $compilerArgs = @("-DCMAKE_C_COMPILER=$((Join-Path $mingw 'gcc.exe') -replace '\\','/')",
                      "-DCMAKE_CXX_COMPILER=$((Join-Path $mingw 'g++.exe') -replace '\\','/')",
                      "-DCMAKE_MAKE_PROGRAM=$((Join-Path $mingw 'ninja.exe') -replace '\\','/')")
}
# The CMake that configured an existing tree keeps building it.
$cmake = Get-CachedValue 'CMAKE_COMMAND'
if (-not $cmake -or -not (Test-Path -LiteralPath $cmake)) {
    $cmake = Join-Path $env:ProgramFiles 'CMake/bin/cmake.exe'
    if ($mingw -and -not (Test-Path -LiteralPath $cmake)) { $cmake = Join-Path $mingw 'cmake.exe' }
}
if (-not (Test-Path -LiteralPath $cmake)) { throw "CMake was not found at $cmake" }
function Invoke-CycleBuild([string[]]$ToolArgs) {
    $quoted = foreach ($value in $ToolArgs) {
        '"' + [regex]::Replace([regex]::Replace($value, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
    }
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $cmake
    $info.Arguments = $quoted -join ' '
    $info.WorkingDirectory = $ProjectRoot
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $info
    try {
        $null = $process.Start()
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        Write-Output $stdout.GetAwaiter().GetResult()
        Write-Output $stderr.GetAwaiter().GetResult()
        if ($process.ExitCode) { throw "CMake failed ($($process.ExitCode))" }
    } finally { $process.Dispose() }
}
if (-not $Generator) { $Generator=$cachedGenerator }
if (-not $Generator) { $Generator='Visual Studio 17 2022' }
if ($Jobs -lt 1) { throw 'Jobs must be positive.' }
# Request actual generated compiler flags before configure (also multi-config).
$query = Join-Path $build '.cmake/api/v1/query/client-nesrecomp-build-record'
New-Item -ItemType Directory -Path $query -Force | Out-Null
[IO.File]::WriteAllText((Join-Path $query 'codemodel-v2'), '')
$configure = @('-S',$ProjectRoot,'-B',$build,'-G',$Generator,
    "-DNESRECOMP_ROOT=$EngineRoot","-DNESRECOMP_ROM=$Rom",
    "-DNESRECOMP_BUILD_PROFILE=$BuildProfile") + $compilerArgs
# Never force a PPU implementation the caller did not ask for. Without a
# request, clear any cached value (earlier versions of this script forced HLE
# into the cache) so the title's CMakeLists or the engine default resolves it.
if ($PpuImplementation) { $configure += "-DNESRECOMP_PPU_IMPL=$PpuImplementation" }
elseif (-not ($CMakeArgs | Where-Object { $_ -match '^-DNESRECOMP_PPU_IMPL[:=]' })) { $configure += '-UNESRECOMP_PPU_IMPL' }
if ($RecompUi) { $configure += "-DNESRECOMP_RECOMP_UI=$RecompUi" }
if ($Generator -like 'Visual Studio*') { $configure += @('-A','x64') }
else { $configure += '-DCMAKE_BUILD_TYPE=Release' }
Invoke-CycleBuild ($configure + $CMakeArgs)
Invoke-CycleBuild @('--build',$build,'--config','Release','--parallel',"$Jobs")
