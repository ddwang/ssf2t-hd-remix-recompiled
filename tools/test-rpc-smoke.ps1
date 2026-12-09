<#
.SYNOPSIS
  Smoke-test runner for the SSF2T HD Remix Test RPC + MCP stack.

.DESCRIPTION
  -Mock      runs the full mock verification suite:
               1. all C++ Test RPC unit/integration tests + fake_server via
                  tools/test-rpc-unit.ps1 -All,
               2. every Python unittest suite under tools/mcp_server/tests/,
               3. tools/mcp_server/scenarios/move_overlay_smoke.py --mock,
                  which drives the built-in Python mock RPC server end to end.
  -Executable <path>
             runs tools/mcp_server/scenarios/move_overlay_smoke.py against a
             real game binary built with SSF2T_ENABLE_TEST_RPC=ON.

  Both switches may be combined; the mock suite runs first, then the real
  binary scenario. Exit code 0 means every requested stage passed, 1 means a
  stage failed, 2 means bad usage.

.EXAMPLE
  .\tools\test-rpc-smoke.ps1 -Mock
  .\tools\test-rpc-smoke.ps1 -Executable build\ssf2t_hd_remix.exe
#>
[CmdletBinding()]
param(
    [switch]$Mock,
    [Parameter(Position = 0)]
    [string]$Executable
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent

if (-not $Mock -and -not $Executable) {
    Write-Host 'Usage: .\tools\test-rpc-smoke.ps1 [-Mock] [-Executable <path-to-game.exe>]'
    Write-Host '  -Mock        C++ unit tests + Python unittests + mock-RPC smoke scenario'
    Write-Host '  -Executable  run the move-overlay smoke scenario against a real binary'
    exit 2
}

# ---------------------------------------------------------------------------
# Locate a working Python 3 interpreter.
# Prefer the explicit per-user install, then the py launcher, then a python.exe
# on PATH that is NOT the Microsoft Store stub.
# ---------------------------------------------------------------------------
function Resolve-Python {
    $candidates = @()
    $direct = Join-Path $env:LOCALAPPDATA 'Programs\Python\Python313\python.exe'
    if (Test-Path $direct) { $candidates += ,@($direct, @()) }

    $pyLauncher = Get-Command py.exe -ErrorAction SilentlyContinue
    if ($pyLauncher) { $candidates += ,@($pyLauncher.Source, @('-3')) }

    $pythonCmd = Get-Command python.exe -ErrorAction SilentlyContinue
    if ($pythonCmd -and $pythonCmd.Source -notlike '*\Microsoft\WindowsApps\*') {
        $candidates += ,@($pythonCmd.Source, @())
    }

    foreach ($candidate in $candidates) {
        $exe = $candidate[0]
        $prefixArgs = $candidate[1]
        $probe = & $exe @prefixArgs -c "import sys; print(sys.version_info[0])" 2>$null
        if ($LASTEXITCODE -eq 0 -and "$probe".Trim() -eq '3') {
            return $exe, $prefixArgs
        }
    }
    return $null, $null
}

$Python, $PythonPrefix = Resolve-Python
if (-not $Python) {
    Write-Host 'ERROR: no working Python 3 interpreter found.' -ForegroundColor Red
    Write-Host 'Install Python 3 (e.g. via winget) or place it on PATH.' -ForegroundColor Red
    exit 1
}
Write-Host "Using Python: $Python $($PythonPrefix -join ' ')"

function Invoke-Stage {
    param(
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][scriptblock]$Action
    )
    Write-Host ''
    Write-Host "== $Name" -ForegroundColor Cyan
    $stageExit = 0
    try {
        & $Action
        $stageExit = $LASTEXITCODE
    } catch {
        Write-Host "   $_" -ForegroundColor Red
        $stageExit = 1
    }
    if ($stageExit -ne 0) {
        Write-Host "STAGE FAILED: $Name (exit code $stageExit)" -ForegroundColor Red
        exit 1
    }
    Write-Host "STAGE OK: $Name" -ForegroundColor Green
}

function Invoke-PythonModule {
    param(
        [Parameter(Mandatory = $true)][string[]]$ModuleArgs
    )
    Push-Location $Root
    try {
        & $Python @PythonPrefix -m @ModuleArgs
    } finally {
        Pop-Location
    }
}

$UnitScript = Join-Path $PSScriptRoot 'test-rpc-unit.ps1'
$WindowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'

if ($Mock) {
    # -- 1. C++ Test RPC unit & integration tests (single VsDevCmd init) -------
    Invoke-Stage -Name 'C++ unit tests: test-rpc-unit.ps1 -All' -Action {
        & $WindowsPowerShell -NoProfile -ExecutionPolicy Bypass -File $UnitScript -All
    }

    # -- 2. Python unittest suites (client, server, tools, visual diff) --------
    Invoke-Stage -Name 'Python unittests: tools/mcp_server/tests' -Action {
        Invoke-PythonModule -ModuleArgs @('unittest', 'discover', '-s', 'tools/mcp_server/tests', '-v')
    }

    # -- 3. End-to-end smoke scenario against the built-in mock RPC server -----
    Invoke-Stage -Name 'Smoke scenario: move_overlay_smoke --mock' -Action {
        Invoke-PythonModule -ModuleArgs @(
            'tools.mcp_server.scenarios.move_overlay_smoke', '--mock'
        )
    }
}

if ($Executable) {
    if (-not (Test-Path -PathType Leaf $Executable)) {
        Write-Host "ERROR: executable not found: $Executable" -ForegroundColor Red
        Write-Host 'Build the game with -DSSF2T_ENABLE_TEST_RPC=ON first.' -ForegroundColor Red
        exit 1
    }
    # Resolve against the caller's location now; Invoke-PythonModule runs from $Root.
    $Executable = (Resolve-Path -LiteralPath $Executable).Path
    Invoke-Stage -Name "Smoke scenario: move_overlay_smoke --executable $Executable" -Action {
        Invoke-PythonModule -ModuleArgs @(
            'tools.mcp_server.scenarios.move_overlay_smoke',
            '--executable', $Executable
        )
    }
}

Write-Host ''
Write-Host 'ALL REQUESTED SMOKE STAGES PASSED' -ForegroundColor Green
exit 0