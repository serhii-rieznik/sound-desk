param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Release',
    [string] $FFmpegRoot = (Join-Path $PSScriptRoot 'build\ffmpeg'),
    [string] $FFmpegSource = (Join-Path $PSScriptRoot 'build\deps\ffmpeg-8.1.4'),
    [switch] $Portable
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
$build = Join-Path $PSScriptRoot 'build'
$buildId = [guid]::NewGuid().ToString('N')
$layoutKind = if ($Portable) { 'portable' } else { 'deploy' }
$layout = (New-Item -ItemType Directory (Join-Path $build "$layoutKind-x64-$version-$buildId")).FullName
$packages = (New-Item -ItemType Directory -Force (Join-Path $build 'packages')).FullName
$intermediate = Join-Path $build "obj\x64\$Configuration"
$buildOptions = @()
if ($Portable) {
    $intermediate = Join-Path $build "obj\x64\portable\$Configuration"
    $buildOptions = @('-p:WindowsPackageType=None', '-p:AppxPackage=false', '-p:WindowsAppSDKSelfContained=false',
        '-p:WindowsAppSDKBootstrapAutoInitializeOptions_OnNoMatch_ShowUI=true',
        "-p:PortableLayout=$layout")
}
& $msbuild $project -restore -p:RestorePackagesConfig=true "-p:Configuration=$Configuration" -p:Platform=x64 `
    "-p:FFmpegRoot=$FFmpegRoot" "-p:FFmpegSource=$FFmpegSource" @buildOptions -m -nologo -v:minimal
if ($LASTEXITCODE) { throw 'Sound Desk compilation failed.' }

$generated = Join-Path $intermediate 'Generated Files'
$assets = (New-Item -ItemType Directory -Force (Join-Path $layout 'Assets')).FullName
Copy-Item -LiteralPath (Join-Path $generated 'App.xbf'),(Join-Path $generated 'MainWindow.xbf') -Destination $layout -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'ThirdPartyNotices.txt'),(Join-Path $PSScriptRoot 'build-ffmpeg.ps1') `
    -Destination $layout -Force
Copy-Item -LiteralPath (Join-Path $FFmpegSource 'COPYING.LGPLv2.1') `
    -Destination (Join-Path $layout 'FFmpeg-LGPL-2.1.txt') -Force
Copy-Item -LiteralPath $ffmpegLibraries -Destination $layout

$priRoot = $layout
$priOptions = @()
if ($Portable) {
    $sourceAssets = Join-Path $PSScriptRoot 'Assets'
    Copy-Item -LiteralPath (Join-Path $sourceAssets 'Square44x44Logo.png') -Destination $assets
    Get-ChildItem -LiteralPath $sourceAssets -Filter 'Square44x44Logo.scale-*.png' -File | Copy-Item -Destination $assets

    $priRoot = (New-Item -ItemType Directory (Join-Path $build "pri-$buildId")).FullName
    Copy-Item -LiteralPath $assets -Destination $priRoot -Recurse
    Copy-Item -LiteralPath (Join-Path $layout 'App.xbf'),(Join-Path $layout 'MainWindow.xbf') -Destination $priRoot
} else {
    $manifest = Join-Path $layout 'AppxManifest.xml'
    Copy-Item -LiteralPath $sourceManifest -Destination $manifest
    Copy-Item -LiteralPath (Join-Path $build "x64\$Configuration\SoundDesk.exe") -Destination $layout
    Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'Assets') -Filter '*.png' -File | Copy-Item -Destination $assets
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Assets\SoundDeskAudio.ico') -Destination $assets
    $priOptions = @('/mn', $manifest)
}

$resourceIndex = Join-Path $layout 'resources.pri'
$priConfig = Join-Path $build "pri-config-$buildId.xml"
$sdk = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$kitBin = Join-Path $sdk 'bin\10.0.26100.0\x64'
$makePri = Join-Path $kitBin 'makepri.exe'
$makeAppx = Join-Path $kitBin 'makeappx.exe'
& $makePri createconfig /cf $priConfig /dq en-US /o > (Join-Path $build 'makepri-config.log')
if ($LASTEXITCODE) { throw 'Could not create the resource index configuration.' }
if ($Portable) {
    $config = [xml](Get-Content -Raw -LiteralPath $priConfig)
    if ($config.resources.packaging) { [void] $config.resources.RemoveChild($config.resources.packaging) }
    $config.Save($priConfig)
}
& $makePri new /pr $priRoot /cf $priConfig @priOptions /of $resourceIndex /o > (Join-Path $build 'makepri.log')
if ($LASTEXITCODE) { throw 'Could not index Sound Desk resources.' }

$configurationSuffix = if ($Configuration -eq 'Debug') { '_Debug' } else { '' }
if ($Portable) {
    $nugetConfig = [xml](Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'packages.config'))
    $sdkPackage = $nugetConfig.packages.package | Where-Object id -eq 'Microsoft.WindowsAppSDK.Runtime'
    $packageDirectory = Join-Path $PSScriptRoot "packages\$($sdkPackage.id).$($sdkPackage.version)"
    $archiveRoot = (New-Item -ItemType Directory (Join-Path $build "launcher-$buildId")).FullName
    $appDirectory = (New-Item -ItemType Directory (Join-Path $archiveRoot 'SoundDesk')).FullName
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Start Sound Desk.cmd') -Destination $archiveRoot
    Copy-Item -LiteralPath (Join-Path $packageDirectory 'license.txt') -Destination (Join-Path $appDirectory 'WindowsAppSDK-License.txt')
    Copy-Item -LiteralPath (Join-Path $packageDirectory 'NOTICE.txt') -Destination (Join-Path $appDirectory 'WindowsAppSDK-Notice.txt')

    $appFiles = @('SoundDesk.exe','Microsoft.WindowsAppRuntime.Bootstrap.dll','App.xbf','MainWindow.xbf',
        'resources.pri','Assets','ThirdPartyNotices.txt','FFmpeg-LGPL-2.1.txt','build-ffmpeg.ps1')
    Copy-Item -LiteralPath ($appFiles | ForEach-Object { Join-Path $layout $_ }) -Destination $appDirectory -Recurse
    Copy-Item -LiteralPath $ffmpegLibraries -Destination $appDirectory

    $zip = Join-Path $packages "SoundDesk_${version}_x64_Portable$configurationSuffix.zip"
    $pendingZip = Join-Path $packages "SoundDesk_${version}_$buildId.zip"
    try {
        $files = Get-ChildItem -LiteralPath $archiveRoot
        Compress-Archive -LiteralPath $files.FullName -DestinationPath $pendingZip
        Move-Item -LiteralPath $pendingZip -Destination $zip -Force
    } finally {
        if (Test-Path -LiteralPath $pendingZip) { Remove-Item -LiteralPath $pendingZip }
    }
    Get-Item -LiteralPath $zip
    return
}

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
