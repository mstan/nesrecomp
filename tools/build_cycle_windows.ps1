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
    # Empty: the title's own selection, else the engine default (HLE).
    [ValidateSet('', 'LLE', 'HLE', 'FRAME', 'NATIVE')][string]$PpuImplementation = '',
    # quick (default): fast day-to-day build; release: full optimization (cmake/NesBuildProfile.cmake).
    [ValidateSet('quick', 'release')][string]$BuildProfile = 'quick'
)
$ErrorActionPreference = 'Stop'
$ProjectRoot = (Resolve-Path -LiteralPath $ProjectRoot).Path
$Rom = (Resolve-Path -LiteralPath $Rom).Path
if (-not $EngineRoot) { $EngineRoot = Split-Path -Parent $PSScriptRoot }
$build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $ProjectRoot $BuildDir }
$cmake = Join-Path $env:ProgramFiles 'CMake/bin/cmake.exe'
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
$cacheFile=Join-Path $build 'CMakeCache.txt'
if (-not $Generator -and (Test-Path -LiteralPath $cacheFile)) {
    $match=[regex]::Match((Get-Content -LiteralPath $cacheFile -Raw),'(?m)^CMAKE_GENERATOR:INTERNAL=(.*)\r?$')
    if ($match.Success) { $Generator=$match.Groups[1].Value.TrimEnd("`r") }
}
if (-not $Generator) { $Generator='Visual Studio 17 2022' }
if ($Jobs -lt 1) { throw 'Jobs must be positive.' }
$configure = @('-S',$ProjectRoot,'-B',$build,'-G',$Generator,
    "-DNESRECOMP_ROOT=$EngineRoot",'-DNESRECOMP_BACKEND=cycle',"-DNESRECOMP_ROM=$Rom",'-DNESRECOMP_ENABLE_TRACE:BOOL=OFF',
    "-DNESRECOMP_BUILD_PROFILE=$BuildProfile")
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
