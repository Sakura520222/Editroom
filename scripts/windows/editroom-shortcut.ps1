[CmdletBinding(SupportsShouldProcess)]
param(
    [switch]$Remove,
    [string]$Executable = (Join-Path $PSScriptRoot 'bin/editroom_qt.exe'),
    [string]$ShortcutDirectory = [Environment]::GetFolderPath('Programs')
)

$ErrorActionPreference = 'Stop'
$executablePath = [IO.Path]::GetFullPath($Executable)
if (-not $ShortcutDirectory) { throw 'Cannot locate the current user Start Menu.' }
$shortcutPath = Join-Path ([IO.Path]::GetFullPath($ShortcutDirectory)) 'Editroom.lnk'
if (-not $Remove -and -not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
    throw "Cannot find Editroom at $executablePath"
}
if ($Remove -and -not (Test-Path -LiteralPath $shortcutPath)) { return }

$shell = New-Object -ComObject WScript.Shell
$shortcut = $null
try {
    $shortcut = $shell.CreateShortcut($shortcutPath)
    if (Test-Path -LiteralPath $shortcutPath) {
        if ($shortcut.TargetPath -ine $executablePath -or $shortcut.Arguments) {
            throw "The existing shortcut belongs to another installation: $shortcutPath"
        }
    }
    if ($Remove) {
        if ($PSCmdlet.ShouldProcess($shortcutPath, 'Remove the current user Editroom shortcut')) {
            Remove-Item -LiteralPath $shortcutPath
        }
    } elseif ($PSCmdlet.ShouldProcess($shortcutPath, 'Create a current user Start Menu shortcut for Editroom Qt')) {
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($shortcutPath)) | Out-Null
        $shortcut.TargetPath = $executablePath
        $shortcut.WorkingDirectory = Split-Path -Parent $executablePath
        $shortcut.Arguments = ''
        $shortcut.Description = 'Editroom Qt video editor'
        $icon = Join-Path (Split-Path -Parent $shortcut.WorkingDirectory) 'Editroom.ico'
        $shortcut.IconLocation = if (Test-Path -LiteralPath $icon -PathType Leaf) { "$icon,0" } else { "$executablePath,0" }
        $shortcut.Save()
    }
} finally {
    if ($shortcut) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shortcut) }
    [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shell)
}
