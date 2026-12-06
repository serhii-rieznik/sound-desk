param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Release',
    [string] $FFmpegRoot = (Join-Path $PSScriptRoot 'build\ffmpeg'),
    [string] $FFmpegSource = (Join-Path $PSScriptRoot 'build\deps\ffmpeg-8.1.4')
)

$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -prerelease -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -find 'MSBuild\Current\Bin\amd64\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'An x64 Visual Studio C++ toolchain is required.' }

$FFmpegRoot = (Resolve-Path -LiteralPath $FFmpegRoot).Path
$FFmpegSource = (Resolve-Path -LiteralPath $FFmpegSource).Path
$project = Join-Path $PSScriptRoot 'SoundDesk.vcxproj'
$sourceManifest = Join-Path $PSScriptRoot 'Package.appxmanifest'
$version = ([xml](Get-Content -Raw -LiteralPath $sourceManifest)).Package.Identity.Version
$ffmpegBin = Join-Path $FFmpegRoot 'bin'
$ffmpegLibraries = foreach ($library in 'avcodec', 'avformat', 'avutil', 'swresample') {
    $files = @(Get-ChildItem -LiteralPath $ffmpegBin -Filter "$library-*.dll" -File)
    if ($files.Count -ne 1) { throw "Expected one $library DLL in $ffmpegBin." }
    $files[0].FullName
}
& $msbuild $project -restore -p:RestorePackagesConfig=true "-p:Configuration=$Configuration" -p:Platform=x64 `
    "-p:FFmpegRoot=$FFmpegRoot" "-p:FFmpegSource=$FFmpegSource" -m -nologo -v:minimal
if ($LASTEXITCODE) { throw 'Sound Desk compilation failed.' }

$build = Join-Path $PSScriptRoot 'build'
$buildId = [guid]::NewGuid().ToString('N')
$layout = (New-Item -ItemType Directory (Join-Path $build "deploy-x64-$version-$buildId")).FullName
$packages = (New-Item -ItemType Directory -Force (Join-Path $build 'packages')).FullName
$manifest = Join-Path $layout 'AppxManifest.xml'
$resourceIndex = Join-Path $layout 'resources.pri'
$priConfig = Join-Path $build 'pri-config.xml'
$generated = Join-Path $build "obj\x64\$Configuration\Generated Files"
$assets = (New-Item -ItemType Directory -Force (Join-Path $layout 'Assets')).FullName

Copy-Item -LiteralPath $sourceManifest -Destination $manifest
Copy-Item -LiteralPath (Join-Path $build "x64\$Configuration\SoundDesk.exe") -Destination $layout -Force
Copy-Item -LiteralPath (Join-Path $generated 'App.xbf'),(Join-Path $generated 'MainWindow.xbf') -Destination $layout -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'ThirdPartyNotices.txt'),(Join-Path $PSScriptRoot 'build-ffmpeg.ps1') `
    -Destination $layout -Force
Copy-Item -LiteralPath (Join-Path $FFmpegSource 'COPYING.LGPLv2.1') `
    -Destination (Join-Path $layout 'FFmpeg-LGPL-2.1.txt') -Force
Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'Assets') -Filter '*.png' -File | Copy-Item -Destination $assets -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Assets\SoundDeskAudio.ico') -Destination $assets
Copy-Item -LiteralPath $ffmpegLibraries -Destination $layout

$sdk = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$kitBin = Join-Path $sdk 'bin\10.0.26100.0\x64'
$makePri = Join-Path $kitBin 'makepri.exe'
$makeAppx = Join-Path $kitBin 'makeappx.exe'
& $makePri createconfig /cf $priConfig /dq en-US /o > (Join-Path $build 'makepri-config.log')
if ($LASTEXITCODE) { throw 'Could not create the resource index configuration.' }
& $makePri new /pr $layout /cf $priConfig /mn $manifest /of $resourceIndex /o > (Join-Path $build 'makepri.log')
if ($LASTEXITCODE) { throw 'Could not index Sound Desk resources.' }

$configurationSuffix = if ($Configuration -eq 'Debug') { '_Debug' } else { '' }
$msix = Join-Path $packages "SoundDesk_${version}_x64$configurationSuffix.msix"
$pendingPackage = Join-Path $packages "SoundDesk_${version}_$buildId.msix"
try {
    & $makeAppx pack /d $layout /p $pendingPackage
    if ($LASTEXITCODE) { throw 'MSIX packaging failed.' }
    Move-Item -LiteralPath $pendingPackage -Destination $msix -Force
} finally {
    if (Test-Path -LiteralPath $pendingPackage) { Remove-Item -LiteralPath $pendingPackage }
}
Write-Host "Development manifest $manifest"
Get-Item -LiteralPath $msix
