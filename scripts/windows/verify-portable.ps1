param(
    [Parameter(Mandatory)]
    [string]$Bundle,
    [ValidateSet('gtk', 'qt')]
    [string]$Frontend = 'qt'
)

$ErrorActionPreference = 'Stop'
$Bundle = (Resolve-Path -LiteralPath $Bundle).Path
$bin = Join-Path $Bundle 'bin'
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
$env:SDL_AUDIODRIVER = 'dummy'
foreach ($name in 'MSYSTEM', 'MLT_REPOSITORY', 'MLT_DATA', 'MLT_PROFILES_PATH', 'GDK_PIXBUF_MODULE_FILE', 'GSETTINGS_SCHEMA_DIR') {
    [Environment]::SetEnvironmentVariable($name, $null, 'Process')
}
if ($Frontend -eq 'qt') {
    foreach ($name in 'QTDIR', 'QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QML_IMPORT_PATH', 'QML2_IMPORT_PATH') {
        [Environment]::SetEnvironmentVariable($name, $null, 'Process')
    }
    $env:QT_QPA_PLATFORM = 'windows'
    $env:QT_QUICK_BACKEND = 'software'
    $env:QT_FORCE_STDERR_LOGGING = '1'
}

function Invoke-Verified([string]$Path, [string[]]$Arguments, [string]$Failure, [string[]]$RequiredOutput) {
    # Use a native process and read its exit code directly. Quote each argument
    # for Windows argv, including bundle paths with whitespace or trailing slashes.
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Path
    $info.WorkingDirectory = $bin
    $info.Arguments = ($Arguments | ForEach-Object {
        '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
    }) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(120000)) {
            $process.Kill()
            throw "$Failure (timed out)"
        }
        $output = $stdout.GetAwaiter().GetResult()
        [Console]::Error.Write($stderr.GetAwaiter().GetResult())
        if (-not $RequiredOutput -or $process.ExitCode -ne 0) {
            [Console]::Out.Write($output)
        }
        if ($process.ExitCode -ne 0) {
            throw "$Failure (exit code $($process.ExitCode))"
        }
        foreach ($pattern in $RequiredOutput) {
            $match = [regex]::Match($output, $pattern)
            if (-not $match.Success) {
                throw "$Failure (missing $pattern)"
            }
            [Console]::Out.WriteLine($match.Value)
        }
    } finally {
        $process.Dispose()
    }
}

if ($Frontend -eq 'gtk') {
    $editroom = Join-Path $bin 'editroom.exe'
    Invoke-Verified $editroom @('--help') 'Editroom failed to launch from the portable directory'
} else {
    $editroom = Join-Path $bin 'editroom_qt.exe'
}

$ffmpeg = Join-Path $bin 'ffmpeg.exe'
if (Test-Path -LiteralPath (Join-Path $Bundle 'licenses\hardware-encoder-sources.txt')) {
    Invoke-Verified $ffmpeg @('-hide_banner', '-encoders') 'The bundled FFmpeg is missing an optional Main10 encoder' @(
        '(?m)^\s*V\S+\s+hevc_nvenc\s+[^\r\n]+',
        '(?m)^\s*V\S+\s+hevc_amf\s+[^\r\n]+'
    )
}
Invoke-Verified $ffmpeg @('-hide_banner', '-f', 'lavfi', '-i', 'color=black:s=160x90:r=30:d=0.25', '-pix_fmt', 'nv12', '-c:v', 'h264_mf', '-hw_encoding', '0', '-f', 'null', '-') 'Windows Media Foundation failed to encode H.264'

Invoke-Verified (Join-Path $bin 'editroom_smoke.exe') @('.\ffmpeg.exe') 'The bundled A/V pipeline failed its integration test'
Invoke-Verified (Join-Path $bin 'editroom_mlt_preview_test.exe') @() 'The bundled native downscale or interlaced normalizer failed'

Invoke-Verified (Join-Path $bin 'editroom_export_formats.exe') @('.\ffmpeg.exe') 'The bundled HEVC and WAV exporters failed'

Invoke-Verified (Join-Path $bin 'editroom_fade_test.exe') @('.\ffmpeg.exe') 'The bundled fades or title and solid generators failed'

Invoke-Verified (Join-Path $bin 'editroom_clip_time_test.exe') @('.\ffmpeg.exe') 'The bundled clip timing and pitch-preserving audio failed'

Invoke-Verified (Join-Path $bin 'editroom_scrub_proxy_test.exe') @('.\ffmpeg.exe') 'The bundled scrub proxy generation or source selection failed'
Invoke-Verified (Join-Path $bin 'editroom_scrub_audio_test.exe') @('.\ffmpeg.exe') 'The bundled timeline scrub audio rendering failed'
Invoke-Verified (Join-Path $bin 'editroom_audio_waveform_test.exe') @('.\ffmpeg.exe') 'Bundled audio waveform decoding failed'
Invoke-Verified (Join-Path $bin 'editroom_audio_duck_test.exe') @('.\ffmpeg.exe') 'Bundled audio ducking or project compatibility failed'
Invoke-Verified (Join-Path $bin 'editroom_audio_waveform_cache_test.exe') @() 'Waveforms could not be reused after restarting'
Invoke-Verified (Join-Path $bin 'editroom_loudness_test.exe') @() 'Loudness processing or true peak limiting failed'
Invoke-Verified (Join-Path $bin 'editroom_export_loudness_test.exe') @('.\ffmpeg.exe') 'Bundled WAV or MP4 loudness export failed'
Invoke-Verified (Join-Path $bin 'editroom_source_frames_test.exe') @('.\ffmpeg.exe') 'Bundled original-media frame decoding failed'

if ($Frontend -eq 'qt') {
    $arguments = @('.\ffmpeg.exe', '.\editroom_qt.exe')
    Invoke-Verified (Join-Path $bin 'editroom_qt_tests.exe') $arguments 'The bundled Qt editor or its media integration failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_export_test.exe') $arguments 'The bundled Qt MCP export or shared queue failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_images_test.exe') $arguments 'The bundled Qt MCP frame or source imaging failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_timeline_test.exe') $arguments 'The bundled Qt MCP timeline controls or undo history failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_project_test.exe') $arguments 'Bundled Qt MCP media import, clip placement or project saving failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_edits_test.exe') $arguments 'Bundled Qt MCP clip editing tools failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_effects_test.exe') $arguments 'Bundled Qt MCP effect rendering or atomic edits failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_auto_edit_test.exe') $arguments 'Bundled Qt MCP automatic editing or cancellation failed'
    $portrait = Join-Path (Split-Path -Parent $Bundle) 'fixtures\nasa-astronaut.jpg'
    Invoke-Verified (Join-Path $bin 'editroom_qt_media_analysis_test.exe') @('.\ffmpeg.exe', $portrait) 'Bundled media analysis failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_mcp_analysis_test.exe') ($arguments + @($portrait)) 'Bundled Qt MCP read-only media analysis failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_scene_search_test.exe') @('.\ffmpeg.exe', $portrait) 'Bundled Qt scene indexing and search failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_agent_connect_test.exe') @('.\editroom_qt.exe') 'Bundled Qt agent connections or relocated stdio bridge failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_scrubbing_test.exe') @('.\ffmpeg.exe') 'The bundled Qt cache or scrub presentation failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_media_edit_test.exe') @('.\ffmpeg.exe') 'The bundled Qt media editing or relinking failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_source_preview_test.exe') @('.\ffmpeg.exe') 'The bundled source preview or timeline handoff failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_audio_scrub_test.exe') @() 'The bundled Qt audio scrub handoff failed'
    Invoke-Verified (Join-Path $bin 'editroom_qt_audio_scrub_test.exe') @('--disk') 'The bundled Qt audio scrub PCM capture failed'
}

# Keep the diagnostic fixtures beside the staging bundle so neither ZIP includes them.
$formatCheckDir = Join-Path (Split-Path -Parent $Bundle) ('format-check-' + [Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($formatCheckDir) | Out-Null
$inputFile = Join-Path $formatCheckDir 'clip.mp4'
$checkOutput = Join-Path $formatCheckDir 'out'
Invoke-Verified $ffmpeg @('-v', 'error', '-f', 'lavfi', '-i', 'testsrc2=s=160x90:r=24:d=0.5',
    '-f', 'lavfi', '-i', 'sine=440:d=0.5', '-c:v', 'mpeg4', '-c:a', 'aac', $inputFile) 'Could not create a format-check fixture'
Invoke-Verified $editroom @('--format-check', $checkOutput, $inputFile) 'The portable format check failed'
foreach ($name in 'clip.mp4', 'formats.room') {
    if (-not (Test-Path -LiteralPath (Join-Path $checkOutput $name) -PathType Leaf)) {
        throw "The portable format check did not write $name"
    }
}
