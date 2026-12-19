# Package a cycle game without player data or ROMs. No publishing.
param(
    [Parameter(Mandatory)][string]$ProjectRoot,
    [Parameter(Mandatory)][string]$Target,
    [Parameter(Mandatory)][string]$Title,
    [string]$BuildDir = 'build_release',
    [string]$ArchiveName,
    [string]$Rom,
    [string]$EngineRoot,
    [string]$RecompUi,
    [string[]]$CMakeArgs = @(),
    [string]$GameNotes = '',
    [string]$OutputDirectory,
    [string]$ReadmeText,
    [string]$RedistDir,
    [string]$PackageRoot,
    [hashtable]$AdditionalFiles = @{},
    [scriptblock]$StageHook,
    [scriptblock]$ValidateStage,
    [string]$AuthoredModState,
    [switch]$SkipBuild,
    [ValidateSet('', 'LLE', 'HLE', 'FRAME', 'NATIVE')][string]$PpuImplementation = '',
    # Packages are always the optimized release profile (cmake/NesBuildProfile.cmake).
    # Kept so existing `-BuildProfile release` commands still work; quick is refused.
    [string]$BuildProfile = 'release',
    # Explicit local review archives may retain TCP/rings; never publish them.
    [ValidateSet('player', 'private-review')][string]$PackagePurpose = 'player',
    # Passed to build_cycle_windows.ps1: empty keeps an existing tree's toolchain and
    # gives a fresh tree MinGW when installed (else MSVC).
    [ValidateSet('', 'MinGW', 'MSVC')][string]$Toolchain = '',
    [string]$Generator,
    [int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release_windows_common.ps1')
$ProjectRoot = (Resolve-Path -LiteralPath $ProjectRoot).Path
$build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $ProjectRoot $BuildDir }
$releaseHowTo = "Build the release profile with this packager (omit -SkipBuild; it configures -DNESRECOMP_BUILD_PROFILE=release), " +
    "or run tools/build_cycle_windows.ps1 -BuildProfile release on the tree first."
if ($BuildProfile -ne 'release') {
    throw "Refusing to package a '$BuildProfile' build: published builds use the optimized release profile. $releaseHowTo"
}
if (-not $SkipBuild) {
    if (-not $Rom) { throw 'Supply -Rom with the original ROM path.' }
    $buildArgs = @{ ProjectRoot = $ProjectRoot; Rom = $Rom; BuildDir = $build; EngineRoot = $EngineRoot; RecompUi = $RecompUi
                    CMakeArgs = (@($CMakeArgs) + '-DNESRECOMP_BUILD_INPUT_PATHS=OFF' + '-DNESRECOMP_NET_ICE=ON'); PpuImplementation = $PpuImplementation
                    BuildProfile = 'release'; Jobs = $Jobs; Toolchain = $Toolchain }
    if ($Generator) { $buildArgs.Generator = $Generator }
    & (Join-Path $PSScriptRoot 'build_cycle_windows.ps1') @buildArgs
}
$cacheFile = Join-Path $build 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cacheFile)) { throw "No configured build tree at $build. $releaseHowTo" }
$cache = Get-Content -LiteralPath $cacheFile -Raw
# Quick (-O1) builds are for local iteration only and are never packaged, with
# or without -SkipBuild: the tree's own cache decides.
$profileSetting = [regex]::Match($cache, '(?m)^NESRECOMP_BUILD_PROFILE:[^=]*=(.*?)\r?$')
$treeProfile = if ($profileSetting.Success) { $profileSetting.Groups[1].Value } else { '' }
if ($treeProfile -ne 'release') {
    $shown = if ($treeProfile) { $treeProfile } else { 'none recorded' }
    throw "Refusing to package $build`: it was configured with the '$shown' build profile (NESRECOMP_BUILD_PROFILE), not 'release'. Quick builds are for local iteration and are never published. $releaseHowTo"
}
$buildType = [regex]::Match($cache, '(?m)^CMAKE_BUILD_TYPE:[^=]*=(.*?)\r?$')
$multiConfig = $cache -match '(?m)^CMAKE_CONFIGURATION_TYPES:[^=]*=.+$'
if (-not $multiConfig -and (-not $buildType.Success -or $buildType.Groups[1].Value -ne 'Release')) {
    throw "Refusing to package $build`: CMAKE_BUILD_TYPE is '$($buildType.Groups[1].Value)', not Release. $releaseHowTo"
}
# Player packages are built on the default engine path without the developer
# surface: the LLE reference build and NESRECOMP_DEV_UI builds are not released.
if ($cache -match '(?m)^NESRECOMP_ENGINE_PATH:STRING=lle\r?$') { throw 'Refusing to package the LLE reference build.' }
if ($cache -match '(?m)^NESRECOMP_DEV_UI:BOOL=ON\r?$') { throw 'Refusing to package a diagnostic build (NESRECOMP_DEV_UI).' }
# The debug rings are a debug tool; a player package never has them (cyc.cmake).
if ($PackagePurpose -eq 'player') {
    if ($cache -match '(?m)^RECOMP_DIAGNOSTICS_REVIEW:[^=]+=(?i:ON|TRUE|YES|1)\r?$') { throw 'Refusing to package a developer review build.' }
    if ($cache -match '(?m)^NESRECOMP_DEBUG_RINGS:STRING=ON\r?$') { throw 'Refusing to package a build with the debug rings (NESRECOMP_DEBUG_RINGS=ON).' }
    if ($cache -match '(?m)^NESRECOMP_DEBUG_TCP:STRING=ON\r?$') { throw 'Refusing to package a build with debug TCP (NESRECOMP_DEBUG_TCP=ON).' }
    if ($cache -match '(?m)^recomp_net_SOURCE_DIR:' -and
        $cache -notmatch '(?m)^NESRECOMP_NET_ICE:BOOL=ON\r?$') {
        throw 'This netplay build lacks online connection support. Re-run the packager without -SkipBuild to enable it.'
    }
}
function Cache-Path([string]$Name, [string]$Fallback) {
    $match = [regex]::Match($cache, '(?m)^'+[regex]::Escape($Name)+':[^=]+=(.+)\r?$')
    # An empty cache entry (e.g. NESRECOMP_RECOMP_UI:STRING=) means "not set".
    if ($match.Success -and $match.Groups[1].Value.TrimEnd("`r")) { return $match.Groups[1].Value.TrimEnd("`r") }
    return $Fallback
}
$EngineRoot = Cache-Path 'NESRECOMP_ROOT' (Join-Path $ProjectRoot 'nesrecomp')
$RecompUi = Cache-Path 'NESRECOMP_RECOMP_UI' (Join-Path $ProjectRoot 'recomp-ui')
$startupDiagnostics = $cache -match '(?m)^NESRECOMP_STARTUP_DIAGNOSTICS:BOOL=ON\r?$'
$bin = Get-CycleRuntimeDirectory $build $Target
& (Join-Path $PSScriptRoot 'stage_windows_runtime.ps1') -BuildDir $build -Target $Target -RedistDir $RedistDir
foreach ($dependency in "$Target.exe",'SDL2.dll','assets') {
    if (-not (Test-Path -LiteralPath (Join-Path $bin $dependency))) { throw "Missing release dependency: $dependency" }
}
$out = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $ProjectRoot 'release' }
New-Item -ItemType Directory -Path $out -Force | Out-Null
$stage = Join-Path $out ('stage-cycle-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $compiler = Cache-Path 'CMAKE_CXX_COMPILER' (Cache-Path 'CMAKE_C_COMPILER' '')
    $compilerBin = if ($compiler) { Split-Path -Parent $compiler } else { '' }
    $gnuRuntimes = @('libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll')
    $gnu = $compilerBin -and (Test-Path -LiteralPath (Join-Path $compilerBin 'libstdc++-6.dll'))
    foreach ($file in "$Target.exe",'SDL2.dll','msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll',
                     'msvcp140_1.dll','msvcp140_2.dll','concrt140.dll','vccorlib140.dll',
                     'msvcp140_atomic_wait.dll','msvcp140_codecvt_ids.dll',
                     'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll') {
        $source = Join-Path $bin $file
        if ($gnu -and $file -in $gnuRuntimes -and -not (Test-Path -LiteralPath $source)) {
            $source = Join-Path $compilerBin $file
            if (-not (Test-Path -LiteralPath $source)) { throw "Missing GNU runtime dependency: $file" }
        }
        if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $stage }
    }
    Copy-Item -LiteralPath (Join-Path $bin 'assets') -Destination (Join-Path $stage 'assets') -Recurse
    if ($startupDiagnostics) {
        # The player's guide and the loader-failure helper, for this program.
        $guide = (Get-Content -LiteralPath (Join-Path $EngineRoot 'tools/release-diagnostics/DIAGNOSTICS.md') -Raw).Replace('@TARGET@', $Target)
        [IO.File]::WriteAllText((Join-Path $stage 'DIAGNOSTICS.md'), $guide, (New-Object Text.UTF8Encoding $false))
        $helper = "@echo off`r`ncd /d `"%~dp0`"`r`npowershell.exe -NoProfile -ExecutionPolicy Bypass -File `"%~dp0Collect-Diagnostics.ps1`" -Target `"$Target.exe`"`r`npause`r`n"
        [IO.File]::WriteAllText((Join-Path $stage 'Collect-Diagnostics.cmd'), $helper, [Text.Encoding]::ASCII)
        Copy-Item -LiteralPath (Join-Path $EngineRoot 'tools/Collect-Diagnostics.ps1') -Destination $stage
    }
    $preloaded = if ($PackageRoot) { (Resolve-Path -LiteralPath $PackageRoot).Path } else { Join-Path $ProjectRoot 'mods/preloaded/packages' }
    if (Test-Path -LiteralPath $preloaded) {
        New-Item -ItemType Directory -Path (Join-Path $stage 'mods') | Out-Null
        Copy-Item -LiteralPath $preloaded -Destination (Join-Path $stage 'mods/packages') -Recurse
    }
    # Framework packages the build staged beside the executable (nesrecomp.*,
    # e.g. the default-on replay capture: nesrecomp_cyc_stage_replay_package).
    $built = Join-Path $bin 'mods/packages'
    if (Test-Path -LiteralPath $built) {
        foreach ($package in Get-ChildItem -LiteralPath $built -Directory -Filter 'nesrecomp.*') {
            $destination = Join-Path $stage 'mods/packages'
            New-Item -ItemType Directory -Path $destination -Force | Out-Null
            if (-not (Test-Path -LiteralPath (Join-Path $destination $package.Name))) {
                Copy-Item -LiteralPath $package.FullName -Destination $destination -Recurse
            }
        }
    }
    $licenses = @{
        'NESRecomp-LICENSE.txt' = (Join-Path $EngineRoot 'LICENSE')
        'SDL2-COPYING.txt' = (Join-Path $EngineRoot 'runner/external/SDL2/COPYING.txt')
        'recomp-ui-LICENSE.txt' = (Join-Path $RecompUi 'LICENSE')
        'ImGui-LICENSE.txt' = (Join-Path $RecompUi 'src/third_party/imgui/LICENSE.txt')
    }
    # FetchContent can be overridden independently of the engine checkout.
    # Use the sources that configured this binary, including non-default RB roots.
    foreach ($dependency in @(
        @{ Cache = 'recomp_net_SOURCE_DIR'; Notice = 'recomp-net-LICENSE.txt' },
        @{ Cache = 'retcomm_rbengine_SOURCE_DIR'; Notice = 'retcomm-rbengine-LICENSE.txt' },
        @{ Cache = 'libjuice_SOURCE_DIR'; Notice = 'libjuice-LICENSE.txt' }
    )) {
        $sourceRoot = Cache-Path $dependency.Cache ''
        if ($sourceRoot) { $licenses[$dependency.Notice] = Join-Path $sourceRoot 'LICENSE' }
    }
    # Every shared core is compiled into every program (cmake/NesSharedRuntime.cmake),
    # so each notice is required; a missing one fails below.
    foreach ($provider in 'mod','persistence','input','diagnostics','audio','presentation') {
        $providerRoot = Cache-Path 'NESRECOMP_SHARED_CORE_ROOT' (Join-Path $EngineRoot 'external/shared-cores')
        if ($provider -eq 'persistence') {
            $licenses['zlib-LICENSE.txt'] = Join-Path $providerRoot 'recomp-persistence-core/third_party/zlib/LICENSE'
        }
        $licenses["recomp-$provider-core-LICENSE.txt"] = Join-Path $providerRoot "recomp-$provider-core/LICENSE"
    }
    # These are the fonts in recomp-ui's runtime manifest. The notices include
    # their upstream copyright statements and full redistribution licenses.
    foreach ($font in @(
        @{ File = 'LatoLatin-Regular.ttf'; Notice = 'LatoLatin-OFL.txt' },
        @{ File = 'LatoLatin-Bold.ttf'; Notice = 'LatoLatin-OFL.txt' },
        @{ File = 'NotoSansSymbols2-Regular.ttf'; Notice = 'NotoSansSymbols2-OFL.txt' },
        @{ File = 'OpenMoji-black-glyf.ttf'; Notice = 'OpenMoji-LICENSE.txt' }
    )) {
        if (Test-Path -LiteralPath (Join-Path $stage "assets/fonts/$($font.File)")) {
            $licenses[$font.Notice] = Join-Path $PSScriptRoot "release-licenses/$($font.Notice)"
        }
    }
    if (Test-Path -LiteralPath (Join-Path $stage 'libstdc++-6.dll')) {
        $compiler = Cache-Path 'CMAKE_CXX_COMPILER' ''
        if (-not $compiler) { throw 'Missing compiler identity for GNU runtime notices.' }
        $compilerPrefix = Split-Path -Parent (Split-Path -Parent $compiler)
        foreach ($name in 'COPYING.LIB', 'COPYING.RUNTIME', 'COPYING3', 'README') {
            $licenses["GCC-$name.txt"] = Join-Path $compilerPrefix "share/licenses/gcc-libs/$name"
        }
        $licenses['libwinpthread-COPYING.txt'] = Join-Path $compilerPrefix 'share/licenses/libwinpthread/COPYING'
        $sdlNotice = Join-Path $compilerPrefix 'share/licenses/SDL2/LICENSE.txt'
        if (Test-Path -LiteralPath $sdlNotice) { $licenses['SDL2-runtime-LICENSE.txt'] = $sdlNotice }
    }
    # Some local game projects do not yet carry a separate license file.
    # Bundle it when declared; the required framework/dependency notices stay.
    $gameLicense = Join-Path $ProjectRoot 'LICENSE'
    if (Test-Path -LiteralPath $gameLicense) { $licenses['Game-LICENSE.txt'] = $gameLicense }
    New-Item -ItemType Directory -Path (Join-Path $stage 'licenses') | Out-Null
    foreach ($name in $licenses.Keys) {
        if (-not (Test-Path -LiteralPath $licenses[$name])) { throw "Missing license: $($licenses[$name])" }
        Copy-Item -LiteralPath $licenses[$name] -Destination (Join-Path $stage "licenses/$name")
    }
    $readme = @"
$Title - cycle-accurate NESRecomp

No ROM is included. Select your matching original ROM at first launch.
Arrow keys: D-pad. Z: A. X: B. Enter: Start. Backslash: Select.
Escape: menu. Hold Tab: fast-forward. F7: save-state browser. F8: rewind.
Gamepads and remapping are supported; use Controls (config.ini).
Save states are specific to this build.
$GameNotes
"@
    if ($startupDiagnostics) {
        $readme += "`r`nFor offline gameplay issues, quit normally and send the newest replay ZIP in diagnostics. Startup logs and crash dumps are automatic. See DIAGNOSTICS.md; Collect-Diagnostics.cmd also captures Windows loader failures.`r`n"
    }
    if ($ReadmeText) { $readme = $ReadmeText }
    if ($PackagePurpose -eq 'private-review') { $readme = "PRIVATE REVIEW - optimized developer build; not for publication.`r`n`r`n" + $readme }
    [IO.File]::WriteAllText((Join-Path $stage 'README.txt'),$readme,[Text.Encoding]::UTF8)
    foreach ($relative in $AdditionalFiles.Keys) {
        $destination = [IO.Path]::GetFullPath((Join-Path $stage $relative))
        if (-not $destination.StartsWith([IO.Path]::GetFullPath($stage).TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Additional file escapes staging.' }
        New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
        Copy-Item -LiteralPath $AdditionalFiles[$relative] -Destination $destination -Recurse
    }
    if ($AuthoredModState) {
        New-Item -ItemType Directory -Path (Join-Path $stage 'mods') -Force | Out-Null
        [IO.File]::WriteAllText((Join-Path $stage 'mods/state.toml'),$AuthoredModState,[Text.Encoding]::ASCII)
    }
    if ($StageHook) { & $StageHook $stage $bin }
    if ($ValidateStage) { & $ValidateStage $stage @($licenses.Keys) }

    # Engine-owned metadata follows the title's strict payload allowlist. Read
    # the compiled tree's saved facts, never the packaging tool checkout HEAD.
    $python = Cache-Path 'Python3_EXECUTABLE' (Cache-Path '_Python3_EXECUTABLE' 'python')
    & $python (Join-Path $PSScriptRoot 'build_record.py') stage --stage $stage --build $build --target $Target --purpose $PackagePurpose --binary (Join-Path $bin "$Target.exe")
    if ($LASTEXITCODE -ne 0) { throw 'Could not write the release build record.' }

    $forbidden = @(Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object {
        $_.Extension -in '.nes','.fds','.qd','.rom','.sav','.srm','.fdssave','.state','.cycstate','.log','.dmp','.pdb' -or
        # Capture files hold game code bytes (game.toml cycle_capture_file).
        $_.Name -like 'cyc_captures*' -or
        ($_.Name -in 'rom.cfg','config.ini','keybinds.ini','debug.ini','state.toml' -and
         -not ($AuthoredModState -and $_.FullName -eq (Join-Path $stage 'mods/state.toml') -and
                   (Get-Content -LiteralPath $_.FullName -Raw) -ceq $AuthoredModState))
    })
    if ($forbidden.Count) { throw 'Player or ROM data found in release staging.' }
    # Compiled code is expected. Do not compare executable byte windows with
    # original images; the staged whole-image/user-data guard above is enough.
    if (-not $ArchiveName) {
        $ArchiveName = if ($PackagePurpose -eq 'private-review') { "$Target-private-review-windows-x64.zip" } else { "$Target-windows-x64.zip" }
    }
    if ([IO.Path]::GetFileName($ArchiveName) -ne $ArchiveName) { throw 'ArchiveName must be a filename.' }
    if ($PackagePurpose -eq 'private-review' -and $ArchiveName -notmatch '-private-review(?:-|\.)') { throw 'Private review ArchiveName must contain -private-review.' }
    $zip = Join-Path $out $ArchiveName
    New-VerifiedReleaseArchive $stage $zip
    Write-Output "Created $zip"
} finally {
    Remove-VerifiedReleaseStage $stage $out $ProjectRoot
}
