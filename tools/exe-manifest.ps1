<#
.SYNOPSIS
  Reads the application manifest (RT_MANIFEST, ID 1) of a Windows executable and checks the parts the release relies on.
  Dot-source this file. package-release.ps1 uses it; test-exe-manifest.ps1 tests it.
#>

if (-not ('Ssf2tExeManifest' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Ssf2tExeManifest {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr LoadLibraryExW(string path, IntPtr file, uint flags);
    [DllImport("kernel32.dll")] static extern bool FreeLibrary(IntPtr module);
    [DllImport("kernel32.dll")] static extern IntPtr FindResourceW(IntPtr module, IntPtr name, IntPtr type);
    [DllImport("kernel32.dll")] static extern IntPtr LoadResource(IntPtr module, IntPtr resource);
    [DllImport("kernel32.dll")] static extern IntPtr LockResource(IntPtr data);
    [DllImport("kernel32.dll")] static extern uint SizeofResource(IntPtr module, IntPtr resource);
    // LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE: map the resources without running anything.
    public static byte[] Read(string path) {
        IntPtr module = LoadLibraryExW(path, IntPtr.Zero, 0x22);
        if (module == IntPtr.Zero) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), path);
        try {
            IntPtr resource = FindResourceW(module, (IntPtr)1, (IntPtr)24);
            if (resource == IntPtr.Zero) return null;
            uint size = SizeofResource(module, resource);
            IntPtr data = LockResource(LoadResource(module, resource));
            if (data == IntPtr.Zero) return null;
            byte[] bytes = new byte[size];
            Marshal.Copy(data, bytes, 0, (int)size);
            return bytes;
        } finally {
            FreeLibrary(module);
        }
    }
}
'@
}

# The manifest text of the executable, or $null when it has none.
function Get-ExeManifest([string]$Path) {
    $bytes = [Ssf2tExeManifest]::Read((Resolve-Path -LiteralPath $Path).ProviderPath)
    if ($null -eq $bytes) { return $null }
    return [Text.Encoding]::UTF8.GetString($bytes).TrimStart([char]0xFEFF).TrimEnd([char]0)
}

# Problems with a manifest text: it must parse, ask for asInvoker exactly once (lld-link's own UAC block merged
# into a second, ms_asmv1: prefixed trustInfo makes Windows refuse to start the program) and declare PerMonitorV2.
function Test-ExeManifest([string]$Text) {
    if (-not $Text) { return @('the executable has no RT_MANIFEST resource') }
    $xml = [Xml.XmlDocument]::new()
    try { $xml.LoadXml($Text) } catch { return @("the manifest is not valid XML: $($_.Exception.Message)") }
    $problems = @()
    $root = $xml.DocumentElement
    if ($root.LocalName -ne 'assembly' -or $root.NamespaceURI -ne 'urn:schemas-microsoft-com:asm.v1') {
        $problems += "the manifest root is <$($root.Name)>, not an asm.v1 <assembly>"
    }
    $prefixed = @($xml.SelectNodes('//*') | Where-Object { $_.Prefix } | ForEach-Object { $_.Name } | Select-Object -Unique)
    if ($prefixed.Count) { $problems += "the manifest has prefixed elements ($($prefixed -join ', '))" }
    $trust = @($xml.SelectNodes("//*[local-name()='trustInfo']"))
    if ($trust.Count -ne 1) { $problems += "the manifest has $($trust.Count) trustInfo blocks, not 1" }
    $levels = @($xml.SelectNodes("//*[local-name()='requestedExecutionLevel']"))
    if ($levels.Count -ne 1) {
        $problems += "the manifest has $($levels.Count) requestedExecutionLevel entries, not 1"
    } elseif ($levels[0].GetAttribute('level') -ne 'asInvoker') {
        $problems += "the manifest requests level '$($levels[0].GetAttribute('level'))', not asInvoker"
    }
    $awareness = @($xml.SelectNodes("//*[local-name()='dpiAwareness']") | ForEach-Object { $_.InnerText.Trim() })
    if ($awareness -notcontains 'PerMonitorV2') { $problems += 'the manifest does not declare PerMonitorV2 DPI awareness' }
    return $problems
}
