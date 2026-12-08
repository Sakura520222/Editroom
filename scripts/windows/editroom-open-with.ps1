[CmdletBinding(SupportsShouldProcess)]
param(
    [switch]$Unregister,
    [string]$Executable = (Join-Path $PSScriptRoot 'bin/editroom_qt.exe')
)

$ErrorActionPreference = 'Stop'
$executablePath = [IO.Path]::GetFullPath($Executable)
$progId = 'Editroom.Qt.Project'
$classPath = "Software\Classes\$progId"
$extensions = @('.room', '.cutplay')
$user = [Microsoft.Win32.Registry]::CurrentUser

if ($Unregister) {
    $registration = $user.OpenSubKey($classPath)
    if (-not $registration) { return }
    try { $registeredPath = $registration.GetValue('ExecutablePath') }
    finally { $registration.Dispose() }
    if ($registeredPath -ine $executablePath) {
        throw "This file association belongs to a different Editroom installation: $registeredPath"
    }
    if ($PSCmdlet.ShouldProcess($executablePath, 'Remove Editroom from Open with for .room and .cutplay')) {
        foreach ($extension in $extensions) {
            $key = $user.OpenSubKey("Software\Classes\$extension\OpenWithProgids", $true)
            if ($key) {
                try { $key.DeleteValue($progId, $false) }
                finally { $key.Dispose() }
            }
        }
        $user.DeleteSubKeyTree($classPath)
    } else { return }
} else {
    if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
        throw "Cannot find Editroom at $executablePath"
    }
    if ($PSCmdlet.ShouldProcess($executablePath, 'Add Editroom to Open with for .room and .cutplay')) {
        $registration = $user.CreateSubKey($classPath)
        try {
            $registration.SetValue('', 'Editroom Project')
            $registration.SetValue('ExecutablePath', $executablePath)
            $command = $registration.CreateSubKey('shell\open\command')
            try { $command.SetValue('', '"{0}" -- "%1"' -f $executablePath) }
            finally { $command.Dispose() }
        } finally { $registration.Dispose() }
        foreach ($extension in $extensions) {
            $key = $user.CreateSubKey("Software\Classes\$extension\OpenWithProgids")
            try { $key.SetValue($progId, '') }
            finally { $key.Dispose() }
        }
    } else { return }
}

if (-not ('Editroom.ShellAssociations' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
namespace Editroom
{
    public static class ShellAssociations
    {
        [DllImport("shell32.dll")]
        public static extern void SHChangeNotify(int eventId, uint flags, IntPtr first, IntPtr second);
    }
}
'@
}
[Editroom.ShellAssociations]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)
