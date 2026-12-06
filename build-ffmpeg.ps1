param(
    [Parameter(Mandatory)] [string] $Source,
    [Parameter(Mandatory)] [string] $ToolchainBin,
    [Parameter(Mandatory)] [string] $NasmBin
)

$ErrorActionPreference = 'Stop'
$sourceDir = (Resolve-Path -LiteralPath $Source).Path.Replace('\', '/')
$toolchain = (Resolve-Path -LiteralPath $ToolchainBin).Path
$nasm = (Resolve-Path -LiteralPath $NasmBin).Path
$work = Join-Path $PSScriptRoot 'build\ffmpeg-obj'
$prefix = (Join-Path $PSScriptRoot 'build\ffmpeg').Replace('\', '/')
New-Item -ItemType Directory -Force $work | Out-Null

# Keep the built-in audio decoders, including PCM and ADPCM, from this FFmpeg release.
$declarations = Get-Content -Raw -LiteralPath "$sourceDir/libavcodec/allcodecs.c"
$audio = [regex]::Match($declarations, '(?s)/\* audio codecs \*/(.*?)/\* subtitles \*/').Groups[1].Value
$decoders = ([regex]::Matches($audio, 'extern const FFCodec ff_(\w+)_decoder;') |
    ForEach-Object { $_.Groups[1].Value }) -join ','
if (-not $decoders) {
    throw 'Could not identify the audio decoder declarations in the FFmpeg source.'
}

$oldPath = $env:Path
$env:Path = "$toolchain;$nasm;$oldPath"
Push-Location -LiteralPath $work
try {
    $args = @(
        '--arch=x86_64', '--target-os=mingw32', "--prefix=$prefix",
        '--enable-shared', '--disable-static', '--disable-autodetect', '--disable-programs',
        '--disable-doc', '--disable-debug', '--disable-network', '--disable-avdevice',
        '--disable-avfilter', '--disable-swscale', '--disable-encoders', '--disable-muxers',
        '--disable-hwaccels', '--disable-decoders', "--enable-decoder=$decoders",
        '--disable-protocols', '--enable-protocol=file',
        '--disable-demuxer=hls,dash,concat,concatf,ffconcat,image2,image2pipe,dvdvideo'
    )
    & (Join-Path $toolchain 'sh.exe') "$sourceDir/configure" @args
    if ($LASTEXITCODE) { throw 'FFmpeg configure failed.' }
    & (Join-Path $toolchain 'make.exe') '-j12' 'install'
    if ($LASTEXITCODE) { throw 'FFmpeg build failed.' }
} finally {
    Pop-Location
    $env:Path = $oldPath
}
