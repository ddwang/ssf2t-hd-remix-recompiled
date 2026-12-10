<#
.SYNOPSIS
  Checks the RT_MANIFEST reader and checker that package-release.ps1 uses, on fixed manifest texts and on the
  manifest source the game links. Pass -Exe to also check a built ssf2t_hd_remix.exe.
#>
param([string]$Exe)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'exe-manifest.ps1')
$Root = Split-Path $PSScriptRoot -Parent
$failures = 0

function Check([string]$Name, [bool]$Ok, [string]$Detail = '') {
    if ($Ok) { Write-Host "  ok   $Name" } else { Write-Host "  FAIL $Name $Detail"; $script:failures++ }
}

$level = '<requestedExecutionLevel level="asInvoker" uiAccess="false"/>'
$trust = "<trustInfo xmlns=`"urn:schemas-microsoft-com:asm.v3`"><security><requestedPrivileges>$level</requestedPrivileges></security></trustInfo>"
$dpi = '<application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings><dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness></windowsSettings></application>'
# What lld-link 19 embeds when it merges its own UAC block into the manifest (no /MANIFESTUAC:NO).
$merged = '<ms_asmv1:trustInfo xmlns="urn:schemas-microsoft-com:asm.v3" xmlns:ms_asmv1="urn:schemas-microsoft-com:asm.v1"><ms_asmv1:security><ms_asmv1:requestedPrivileges><ms_asmv1:requestedExecutionLevel ms_asmv1:level="asInvoker" ms_asmv1:uiAccess="false"/></ms_asmv1:requestedPrivileges></ms_asmv1:security></ms_asmv1:trustInfo>'
function Manifest([string]$Body) { "<?xml version=`"1.0`" encoding=`"UTF-8`"?><assembly xmlns=`"urn:schemas-microsoft-com:asm.v1`" manifestVersion=`"1.0`">$Body</assembly>" }

$cases = [ordered]@{
    'accepts the release manifest'           = @{ Text = (Manifest "$trust$dpi"); Want = $null }
    'refuses lld-link''s merged UAC block'   = @{ Text = (Manifest "$merged$dpi"); Want = 'prefixed elements' }
    'refuses two trustInfo blocks'           = @{ Text = (Manifest "$trust$trust$dpi"); Want = '2 trustInfo' }
    'refuses no trustInfo block'             = @{ Text = (Manifest $dpi); Want = '0 trustInfo' }
    'refuses no execution level'             = @{ Text = (Manifest ($trust.Replace($level, '') + $dpi)); Want = '0 requestedExecutionLevel' }
    'refuses two execution levels'           = @{ Text = (Manifest ($trust.Replace($level, "$level$level") + $dpi)); Want = '2 requestedExecutionLevel' }
    'refuses requireAdministrator'           = @{ Text = (Manifest ($trust.Replace('asInvoker', 'requireAdministrator') + $dpi)); Want = 'not asInvoker' }
    'refuses a manifest without PerMonitorV2'= @{ Text = (Manifest $trust); Want = 'PerMonitorV2' }
    'refuses broken XML'                     = @{ Text = (Manifest "$trust$dpi").Replace('</assembly>', ''); Want = 'not valid XML' }
    'refuses a missing manifest'             = @{ Text = $null; Want = 'no RT_MANIFEST' }
}
foreach ($name in $cases.Keys) {
    $case = $cases[$name]
    $problems = @(Test-ExeManifest $case.Text)
    if ($null -eq $case.Want) {
        Check $name ($problems.Count -eq 0) ($problems -join '; ')
    } else {
        Check $name (($problems -join "`n") -like "*$($case.Want)*") "got: $($problems -join '; ')"
    }
}

# The manifest the game links must pass as it stands.
$source = Get-Content -Raw (Join-Path $Root 'packaging\windows\ssf2t_hd_remix.manifest')
$problems = @(Test-ExeManifest $source)
Check 'packaging\windows\ssf2t_hd_remix.manifest passes' ($problems.Count -eq 0) ($problems -join '; ')

# The reader finds RT_MANIFEST in a system executable, and returns nothing for a file without it.
$system = Get-ExeManifest (Join-Path ([Environment]::SystemDirectory) 'cmd.exe')
Check 'reads the manifest of cmd.exe' ($system -like '*<assembly*') "got: $system"
$none = Get-ExeManifest (Join-Path ([Environment]::SystemDirectory) 'ntdll.dll')
Check 'finds no manifest in ntdll.dll' ($null -eq $none) "got: $none"

if ($Exe) {
    $problems = @(Test-ExeManifest (Get-ExeManifest $Exe))
    Check "$Exe manifest passes" ($problems.Count -eq 0) ($problems -join '; ')
}

if ($failures) { Write-Host "$failures failure(s)"; exit 1 }
Write-Host 'exe manifest: all checks passed'
