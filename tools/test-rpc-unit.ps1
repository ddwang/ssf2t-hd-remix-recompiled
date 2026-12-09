<#
.SYNOPSIS
  Fast, strict host-only compiler & runner for Test RPC unit/conformance tests.
  Uses Visual Studio's clang++ -std=c++23 -Wall -Wextra -Werror with zero ReXGlue/XEX dependencies.
.EXAMPLE
  .\tools\test-rpc-unit.ps1 -Module disabled
  .\tools\test-rpc-unit.ps1 -Module json
  .\tools\test-rpc-unit.ps1 -Module fake_server
  .\tools\test-rpc-unit.ps1 -All
#>
param(
    [ValidateSet('disabled', 'json', 'input', 'state', 'events', 'png', 'server', 'snapshot', 'capture', 'dispatcher', 'fake_server', '')]
    [string]$Module = '',
    [switch]$All
)
$ErrorActionPreference = 'Stop'
# The SSF2T_SOURCE_DIR define carries escaped quotes (\"...\") written for Windows PowerShell's argument passing;
# PowerShell 7.3+ would escape them again unless it passes native arguments the same way.
$PSNativeCommandArgumentPassing = 'Legacy'

$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')

$VsRoot = Get-VisualStudioRoot
$VsDevCmd = Join-Path $VsRoot 'Common7\Tools\VsDevCmd.bat'
$ClangXX = Join-Path $VsRoot 'VC\Tools\Llvm\x64\bin\clang++.exe'
$ClangC = Join-Path $VsRoot 'VC\Tools\Llvm\x64\bin\clang.exe'

foreach ($t in @($VsDevCmd, $ClangXX, $ClangC)) {
    if (-not (Test-Path $t)) { throw "Missing required VS LLVM tool: $t" }
}

$OutDir = Join-Path $Root 'build-test-rpc-unit'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# Capture VsDevCmd environment once in this script process.
$envDump = & cmd.exe /d /s /c "`"$VsDevCmd`" -arch=amd64 -host_arch=amd64 >nul && set"
if ($LASTEXITCODE -ne 0) { throw "VsDevCmd failed ($LASTEXITCODE)" }
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}

$MinizObj = Join-Path $OutDir 'miniz.obj'
function Ensure-MinizObj {
    if (-not (Test-Path $MinizObj)) {
        & $ClangC -c -O2 -w -o $MinizObj (Join-Path $Root 'src\updater\third_party\miniz\miniz.c')
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling miniz.c" }
    }
}

$RootEsc = $Root.Replace('\', '/')

$SharedStateSources = @(
    'src\test_rpc\state_reader.cpp',
    'src\test_rpc\json_writer.cpp',
    'src\updater\json.cpp',
    'src\online\fight_telemetry.cpp',
    'src\character\fighter_identity.cpp',
    'src\localization\ui_text.cpp',
    'src\localization\game_text.cpp',
    'src\localization\pt_br_ui_text.cpp',
    'src\localization\pt_br_game_text.cpp'
)

$SharedDispatcherSources = @(
    'src\test_rpc\rpc_dispatcher.cpp',
    'src\test_rpc\input_script.cpp',
    'src\test_rpc\event_bus.cpp',
    'src\test_rpc\png_encoder.cpp',
    'src\test_rpc\loopback_server.cpp',
    'src\test_rpc\snapshot_store.cpp',
    'src\online\protocol.cpp',
    'src\online\websocket_frame.cpp',
    'src\online\net_addr.cpp'
) + $SharedStateSources

$Specs = [ordered]@{
    'disabled' = @{
        Sources = @('tests\test_rpc_disabled_tests.cpp')
        Defs    = @("-DSSF2T_SOURCE_DIR=\`"$RootEsc\`"")
        Libs    = @()
        Miniz   = $false
    }
    'json' = @{
        Sources = @('tests\test_rpc_json_tests.cpp', 'src\test_rpc\json_writer.cpp', 'src\updater\json.cpp')
        Defs    = @()
        Libs    = @()
        Miniz   = $false
    }
    'input' = @{
        Sources = @('tests\test_rpc_input_tests.cpp', 'src\test_rpc\input_script.cpp')
        Defs    = @()
        Libs    = @()
        Miniz   = $false
    }
    'state' = @{
        Sources = @('tests\test_rpc_state_tests.cpp') + $SharedStateSources
        Defs    = @('-DSSF2T_TITLE_UPDATE_IMAGE=1')
        Libs    = @()
        Miniz   = $true
    }
    'events' = @{
        Sources = @('tests\test_rpc_events_tests.cpp', 'src\test_rpc\event_bus.cpp')
        Defs    = @()
        Libs    = @()
        Miniz   = $false
    }
    'png' = @{
        Sources = @('tests\test_rpc_png_tests.cpp', 'src\test_rpc\png_encoder.cpp', 'src\online\websocket_frame.cpp')
        Defs    = @()
        Libs    = @()
        Miniz   = $true
    }
    'server' = @{
        Sources = @('tests\test_rpc_server_tests.cpp', 'src\test_rpc\loopback_server.cpp', 'src\online\net_addr.cpp')
        Defs    = @()
        Libs    = @('-lws2_32')
        Miniz   = $false
    }
    'snapshot' = @{
        Sources = @('tests\test_rpc_snapshot_tests.cpp', 'src\test_rpc\snapshot_store.cpp')
        Defs    = @()
        Libs    = @()
        Miniz   = $false
    }
    'capture' = @{
        Sources = @('tests\test_rpc_capture_tests.cpp', 'src\test_rpc\frame_capture.cpp')
        Defs    = @()
        Libs    = @('-lgdi32', '-luser32')
        Miniz   = $false
    }
    'dispatcher' = @{
        Sources = @('tests\test_rpc_dispatcher_tests.cpp') + $SharedDispatcherSources
        Defs    = @('-DSSF2T_TITLE_UPDATE_IMAGE=1')
        Libs    = @('-lws2_32')
        Miniz   = $true
    }
    'fake_server' = @{
        Sources     = @('tests\test_rpc_fake_game_server.cpp') + $SharedDispatcherSources
        Defs        = @('-DSSF2T_TITLE_UPDATE_IMAGE=1')
        Libs        = @('-lws2_32')
        Miniz       = $true
        CompileOnly = $true
        ExeName     = 'test_rpc_fake_game_server.exe'
    }
}

$Targets = if ($All) {
    @('disabled', 'json', 'input', 'state', 'events', 'png', 'server', 'snapshot', 'capture', 'dispatcher', 'fake_server')
} elseif ($Module) {
    @($Module)
} else {
    throw "Pass -Module <name> or -All"
}

$CommonFlags = @(
    '-std=c++23', '-O1', '-g',
    '-Wall', '-Wextra', '-Werror',
    '-Wno-missing-field-initializers',
    "-I$Root\src",
    '-D_CRT_SECURE_NO_WARNINGS'
)

# Count (defsKey, source) occurrences across all selected targets so shared translation units
# are compiled to .obj once per invocation instead of being recompiled for every target.
$SourceUseCount = @{}
foreach ($name in $Targets) {
    $spec = $Specs[$name]
    $defsKey = ($spec.Defs -join '|')
    foreach ($s in $spec.Sources) {
        $k = "$defsKey::$s"
        if ($SourceUseCount.ContainsKey($k)) { $SourceUseCount[$k] += 1 } else { $SourceUseCount[$k] = 1 }
    }
}
$CompiledObjs = @{}

$Failed = @()
foreach ($name in $Targets) {
    $spec = $Specs[$name]
    $exeName = if ($spec.ContainsKey('ExeName')) { $spec.ExeName } else { "test_rpc_$name.exe" }
    $exe = Join-Path $OutDir $exeName
    Write-Host "== Build & run: $name" -ForegroundColor Cyan

    $missing = @($spec.Sources | Where-Object { -not (Test-Path (Join-Path $Root $_)) })
    if ($missing.Count -gt 0) {
        Write-Host "  MISSING source files: $($missing -join ', ')" -ForegroundColor Red
        $Failed += $name
        continue
    }

    $defsKey = ($spec.Defs -join '|')
    $linkInputs = @()
    $objFailed = $false
    foreach ($s in $spec.Sources) {
        $k = "$defsKey::$s"
        if ($SourceUseCount[$k] -gt 1) {
            if (-not $CompiledObjs.ContainsKey($k)) {
                $safeName = ($s -replace '[^A-Za-z0-9_.-]', '_')
                $objPath = Join-Path $OutDir "$safeName.obj"
                $objArgs = @('-c') + $CommonFlags + $spec.Defs + @((Join-Path $Root $s), '-o', $objPath)
                & $ClangXX @objArgs
                if ($LASTEXITCODE -ne 0) {
                    Write-Host "  COMPILE FAILED: $s (for $name)" -ForegroundColor Red
                    $objFailed = $true
                    break
                }
                $CompiledObjs[$k] = $objPath
            }
            $linkInputs += $CompiledObjs[$k]
        } else {
            $linkInputs += (Join-Path $Root $s)
        }
    }
    if ($objFailed) {
        $Failed += $name
        continue
    }

    $args = $CommonFlags + $spec.Defs + $linkInputs
    if ($spec.Miniz) {
        Ensure-MinizObj
        $args += $MinizObj
    }
    $args += $spec.Libs
    $args += @('-o', $exe)

    & $ClangXX @args
    if ($LASTEXITCODE -ne 0) {
        Write-Host "  COMPILE FAILED: $name" -ForegroundColor Red
        $Failed += $name
        continue
    }

    if ($spec.ContainsKey('CompileOnly') -and $spec.CompileOnly) {
        Write-Host "  BUILT: $exe" -ForegroundColor Green
        continue
    }

    & $exe
    if ($LASTEXITCODE -ne 0) {
        Write-Host "  TEST FAILED: $name (exit $LASTEXITCODE)" -ForegroundColor Red
        $Failed += $name
        continue
    }
}

if ($Failed.Count -gt 0) {
    Write-Host "`nFAILED MODULES: $($Failed -join ', ')" -ForegroundColor Red
    exit 1
}
Write-Host "`nALL REQUESTED TEST RPC UNIT TESTS PASSED" -ForegroundColor Green
exit 0
