param(
    [Parameter(Mandatory=$true)][string]$Directory,
    [string]$FFmpeg = 'ffmpeg.exe'
)

$ErrorActionPreference = 'Stop'
[IO.Directory]::CreateDirectory($Directory) | Out-Null
$wave = Join-Path (Resolve-Path -LiteralPath $Directory).Path 'spoken.wav'
$movie = Join-Path (Resolve-Path -LiteralPath $Directory).Path 'delayed-speech.mp4'

Add-Type -AssemblyName System.Speech
$voice = [System.Speech.Synthesis.SpeechSynthesizer]::new()
try {
    $english = @($voice.GetInstalledVoices() | Where-Object { $_.VoiceInfo.Culture.Name -like 'en*' })
    if (!$english.Count) { throw 'An installed English SAPI voice is required for this optional fixture.' }
    $voice.SelectVoice($english[0].VoiceInfo.Name)
    $voice.Rate = -1
    $voice.SetOutputToWaveFile($wave)
    $voice.Speak('The red apple is on the table. Open the window and close the door.')
} finally {
    $voice.Dispose()
}
& $FFmpeg -y -v error -f lavfi -i 'color=black:s=320x180:r=30:d=8' -itsoffset 1.25 -i $wave -map 0:v -map 1:a -c:v mpeg4 -c:a aac -threads 1 $movie
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Write-Output $movie
