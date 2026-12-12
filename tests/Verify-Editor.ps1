# Run after build.ps1 with ffmpeg.exe on PATH and an active audio output.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$tools = & $vswhere -latest -prerelease -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $tools) { throw 'Visual Studio C++ tools were not found.' }
$vcvars = Join-Path $tools 'VC\Auxiliary\Build\vcvars64.bat'
$work = New-Item -ItemType Directory -Path (Join-Path $root "build\verification\editor-$([guid]::NewGuid().ToString('N'))")
$previousPath = $env:PATH
Push-Location $work.FullName
try {
    $env:PATH = "$root\build\ffmpeg\bin;$previousPath"
    $options = '/std:c++20 /utf-8 /EHsc /O2 /MT /W4 /external:W0'
    $includes = "/I""$root"" /external:I""$root\build\ffmpeg\include"" /external:I""$root\build\deps\editor"""
    $sources = ('tests\EditorTests.cpp','Editor.cpp','Player.cpp','Decoder.cpp','Waveform.cpp' |
        ForEach-Object { '"' + (Join-Path $root $_) + '"' }) -join ' '
    $libs = "/LIBPATH:""$root\build\ffmpeg\bin"" avcodec.lib avformat.lib avutil.lib swresample.lib avrt.lib ole32.lib"
    & cmd.exe /d /c "call ""$vcvars"" >nul && cl /nologo $options $includes $sources /link $libs"
    if ($LASTEXITCODE) { throw 'Editor tests failed to compile.' }

    & ffmpeg.exe -v error -f lavfi -i 'aevalsrc=0.15*sin(440*2*PI*t)|0.1*sin(660*2*PI*t):s=48000:d=12' -c:a pcm_f32le tone.wav
    if ($LASTEXITCODE) { throw 'Could not generate test tone.' }
    & .\EditorTests.exe tone.wav normalized.wav tone
    if ($LASTEXITCODE) { throw 'WAV editing or playback failed.' }
    foreach ($extension in 'mp3','aac','mpa','m4a','mp4') {
        $video = if ($extension -eq 'mp4') { @('-f','lavfi','-i','color=s=160x90','-map','1:v','-map','0:a','-c:v','mpeg4') } else { @() }
        $codec = if ($extension -eq 'mpa') { @('-c:a','mp2','-f','mp2') } else { @() }
        & ffmpeg.exe -v error -i tone.wav @video -t 2 -ar 44100 @codec "fixture.$extension"
        if ($LASTEXITCODE) { throw "Could not generate $extension fixture." }
        & .\EditorTests.exe "fixture.$extension" "$extension.wav"
        if ($LASTEXITCODE) { throw "Editing $extension failed." }
    }
} finally {
    $env:PATH = $previousPath
    Pop-Location
}
