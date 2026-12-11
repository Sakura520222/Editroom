param(
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$BuildDirectory,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$SpeechCli,
    [string]$SpeechModel,
    [string]$SpeechFixture,
    [string]$SpeechTestRunner
)

# 从最终 ZIP 验收；不覆盖已有目录，不修改开发环境的持久设置。
$ErrorActionPreference = 'Stop'
$Archive = (Resolve-Path -LiteralPath $Archive).Path
$BuildDirectory = (Resolve-Path -LiteralPath $BuildDirectory).Path
if (Test-Path -LiteralPath $OutputDirectory) { throw '验收目录已存在，请指定新目录。' }
$speech = @($SpeechCli, $SpeechModel, $SpeechFixture) | Where-Object { $_ }
if ($speech.Count -ne 0 -and $speech.Count -ne 3) { throw '语音验收需同时指定程序、模型和素材。' }
if ($speech.Count -eq 3) {
    $SpeechCli = (Resolve-Path -LiteralPath $SpeechCli).Path
    $SpeechModel = (Resolve-Path -LiteralPath $SpeechModel).Path
    $SpeechFixture = (Resolve-Path -LiteralPath $SpeechFixture).Path
    if (-not $SpeechTestRunner) {
        $SpeechTestRunner = Join-Path $BuildDirectory 'editroom_qt_mcp_transcription_test.exe'
    }
    $SpeechTestRunner = (Resolve-Path -LiteralPath $SpeechTestRunner).Path
}
$manifest = Join-Path (Split-Path $Archive) 'SHA256SUMS.txt'
$entry = @(Get-Content -LiteralPath $manifest | Where-Object {
    ($_ -split '\s+', 2)[1].TrimStart('*') -eq [IO.Path]::GetFileName($Archive)
})
if ($entry.Count -ne 1) { throw '校验清单中未找到唯一的运行包。' }
$expected = ($entry[0] -split '\s+', 2)[0]
if ((Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash -ne $expected) {
    throw 'ZIP SHA-256 不匹配。'
}
[IO.Directory]::CreateDirectory($OutputDirectory) | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path
Start-Transcript -LiteralPath (Join-Path $OutputDirectory 'verification.log') | Out-Null
$oldEnvironment = @{}
$names = @('PATH', 'MSYSTEM', 'MLT_REPOSITORY', 'MLT_DATA', 'MLT_PROFILES_PATH',
    'GDK_PIXBUF_MODULE_FILE', 'GSETTINGS_SCHEMA_DIR', 'QTDIR', 'QT_PLUGIN_PATH',
    'QT_QPA_PLATFORM_PLUGIN_PATH', 'QML_IMPORT_PATH', 'QML2_IMPORT_PATH',
    'SDL_AUDIODRIVER', 'QT_QPA_PLATFORM', 'QT_QUICK_BACKEND', 'QT_FORCE_STDERR_LOGGING',
    'EDITROOM_LANGUAGE')
foreach ($name in $names) { $oldEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }

function Invoke-Check([string]$Executable, [string[]]$Arguments, [string]$Name) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Executable
    $info.WorkingDirectory = $bin
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(240000)) { $process.Kill(); throw "$Name 超时。" }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $OutputDirectory "$Name.stdout.log")
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $OutputDirectory "$Name.stderr.log")
        if ($process.ExitCode -ne 0) { throw "$Name 失败，退出码 $($process.ExitCode)。" }
        Write-Output "$Name 通过。"
    } finally { $process.Dispose() }
}

try {
    Write-Output "运行包 SHA-256: $expected"
    $extract = Join-Path $OutputDirectory '全新解压 Editroom'
    Expand-Archive -LiteralPath $Archive -DestinationPath $extract
    $bundle = Join-Path $extract 'Editroom'
    $listed = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $bundle 'FILE-SHA256SUMS.txt') -Encoding utf8) {
        if ($line -notmatch '^([a-f0-9]{64}) [ *](\./.+)$') { throw '无效的包内文件校验条目。' }
        $hash = $Matches[1]
        $relative = $Matches[2].Substring(2)
        $file = [IO.Path]::GetFullPath((Join-Path $bundle $relative))
        if (-not $file.StartsWith($bundle + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
            $listed.ContainsKey($relative)) { throw '重复或越界的包内文件校验条目。' }
        if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $hash) { throw "包内文件 SHA-256 不匹配：$relative" }
        $listed[$relative] = $true
    }
    $files = @(Get-ChildItem -LiteralPath $bundle -Recurse -File | Where-Object { $_.Name -ne 'FILE-SHA256SUMS.txt' })
    if ($files.Count -ne $listed.Count) { throw '包内文件清单不完整。' }
    Write-Output "包内 $($listed.Count) 个文件 SHA-256 全部一致。"
    $bin = Join-Path $bundle 'bin'
    $app = Join-Path $bin 'editroom_qt.exe'
    if ((Get-FileHash -LiteralPath $app).Hash -ne
        (Get-FileHash -LiteralPath (Join-Path $BuildDirectory 'editroom_qt.exe')).Hash) {
        throw '归档内 EXE 与本次构建不一致。'
    }
    Write-Output 'EXE 哈希一致。'
    foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $env:SDL_AUDIODRIVER = 'dummy'
    $env:QT_QPA_PLATFORM = 'windows'
    $env:QT_QUICK_BACKEND = 'software'
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $fixture = Join-Path $OutputDirectory 'clip.mp4'
    Invoke-Check (Join-Path $bin 'ffmpeg.exe') @('-v', 'error', '-f', 'lavfi', '-i',
        'testsrc2=s=160x90:r=24:d=0.5', '-f', 'lavfi', '-i', 'sine=440:d=0.5',
        '-c:v', 'mpeg4', '-c:a', 'aac', $fixture) 'fixture'
    $formats = Join-Path $OutputDirectory '格式验收'
    Invoke-Check $app @('--format-check', $formats, $fixture) 'format-check'
    $room = Join-Path $formats 'formats.room'
    if (-not (Test-Path -LiteralPath $room)) { throw '格式检查没有生成工程。' }
    Invoke-Check $app @('--smoke-test', '--smoke-playback', $room) 'window-playback'
    # Reuse only same-build test executables in the extracted copy. Every app,
    # Qt/plugin/media DLL and FFmpeg process still comes from the final ZIP.
    $env:MLT_REPOSITORY = Join-Path $extract 'Editroom\lib\mlt'
    $env:MLT_DATA = Join-Path $extract 'Editroom\share\mlt'
    $env:MLT_PROFILES_PATH = Join-Path $env:MLT_DATA 'profiles'
    $portrait = Join-Path $PSScriptRoot '..\..\tests\fixtures\analysis\nasa-astronaut.jpg'
    $ffmpeg = Join-Path $bin 'ffmpeg.exe'
    $regressions = @(
        @{ Runner = 'editroom_qt_mcp_effects_test'; Arguments = @($ffmpeg, $app) },
        @{ Runner = 'editroom_qt_mcp_auto_edit_test'; Arguments = @($ffmpeg, $app) },
        @{ Runner = 'editroom_qt_media_analysis_test'; Arguments = @($ffmpeg, $portrait) },
        @{ Runner = 'editroom_qt_mcp_analysis_test'; Arguments = @($ffmpeg, $app, $portrait) }
    )
    if (Test-Path -LiteralPath (Join-Path $BuildDirectory 'editroom_qt_scene_search_test.exe')) {
        $regressions += @{ Runner = 'editroom_qt_scene_search_test'; Arguments = @($ffmpeg, $portrait) }
    }
    if (Test-Path -LiteralPath (Join-Path $BuildDirectory 'editroom_qt_agent_connect_test.exe')) {
        $regressions += @{ Runner = 'editroom_qt_agent_connect_test'; Arguments = @($app) }
    }
    if (Test-Path -LiteralPath (Join-Path $BuildDirectory 'editroom_qt_magic_test.exe')) {
        $regressions += @{ Runner = 'editroom_qt_magic_test'; Arguments = @() }
        foreach ($language in @('zh_CN', 'en_US')) {
            $env:EDITROOM_LANGUAGE = $language
            Invoke-Check $app @('--smoke-test', '--ui-test-output', (Join-Path $OutputDirectory "ui-$language")) "magic-window-$language"
        }
        Remove-Item Env:EDITROOM_LANGUAGE
    }
    if (Test-Path -LiteralPath (Join-Path $BuildDirectory 'editroom_source_frames_test.exe')) {
        $regressions += @{ Runner = 'editroom_source_frames_test'; Arguments = @($ffmpeg, '--timeline') }
    }
    foreach ($regression in $regressions) {
        $runner = Join-Path $bin ($regression.Runner + '.exe')
        Copy-Item -LiteralPath (Join-Path $BuildDirectory ($regression.Runner + '.exe')) -Destination $runner
        try { Invoke-Check $runner $regression.Arguments $regression.Runner }
        finally { Remove-Item -LiteralPath $runner }
    }
    if ($speech.Count -eq 3) {
        # 只在解压副本中放入本次构建的验收程序；模型和 CLI 不随发行包分发。
        $runner = Join-Path $bin 'editroom_qt_mcp_transcription_test.exe'
        Copy-Item -LiteralPath $SpeechTestRunner -Destination $runner
        try {
            $env:MLT_REPOSITORY = Join-Path $extract 'Editroom\lib\mlt'
            $env:MLT_DATA = Join-Path $extract 'Editroom\share\mlt'
            $env:MLT_PROFILES_PATH = Join-Path $env:MLT_DATA 'profiles'
            Invoke-Check $runner @($SpeechCli, $SpeechModel, $SpeechFixture, $app) 'mcp-captions'
        } finally { Remove-Item -LiteralPath $runner }
    }
    # 更新测试的驱动来自构建目录；被替换/启动的应用仍使用最终 ZIP。
    $env:PATH = $oldEnvironment['PATH']
    $compiler = @(Get-Content -LiteralPath (Join-Path $BuildDirectory 'CMakeCache.txt') |
        Where-Object { $_ -match '^CMAKE_CXX_COMPILER:FILEPATH=' })
    if ($compiler.Count -eq 1) {
        $compilerDirectory = Split-Path ($compiler[0] -split '=', 2)[1]
        $env:PATH = "$compilerDirectory;$env:PATH"
    }
    Invoke-Check (Join-Path $BuildDirectory 'editroom_qt_portable_update_test.exe') @(
        '--archive', $Archive, $expected, '--smoke', $room) 'portable-update'
    Write-Output '最终 ZIP 全新解压验收全部通过（非干净系统验收）。'
} finally {
    foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $oldEnvironment[$name], 'Process') }
    Stop-Transcript | Out-Null
}
