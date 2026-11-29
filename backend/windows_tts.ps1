# Offline fallback voice: renders stdin text (UTF-8) with an installed Windows voice to a WAV file.
#   powershell -NoProfile -ExecutionPolicy Bypass -File windows_tts.ps1 <lang: en|de|ar> <out.wav>
# Exit 3 = no voice installed for that language (Settings > Time & language > Speech > Add voices).
param([string]$lang = "en", [Parameter(Mandatory = $true)][string]$out)
$ErrorActionPreference = 'Stop'
[Console]::InputEncoding = [Text.Encoding]::UTF8
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$v = $s.GetInstalledVoices() | Where-Object { $_.Enabled -and $_.VoiceInfo.Culture.TwoLetterISOLanguageName -eq $lang } |
     Select-Object -First 1
if (-not $v) { exit 3 }
$s.SelectVoice($v.VoiceInfo.Name)
$fmt = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(24000,
        [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)
$s.SetOutputToWaveFile($out, $fmt)
$s.Speak([Console]::In.ReadToEnd())
$s.Dispose()
