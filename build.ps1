param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Release',
    [string] $FFmpegRoot = (Join-Path $PSScriptRoot 'build\ffmpeg'),
    [string] $FFmpegSource = (Join-Path $PSScriptRoot 'build\deps\ffmpeg-8.1.4'),
    [switch] $Portable
)

$ErrorActionPreference = 'Stop'
$runtimeLanguages = '^(en|uk)(-|$)'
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
$editor = Join-Path $build 'deps\editor'
New-Item -ItemType Directory -Force (Join-Path $editor 'signalsmith-linear') | Out-Null
function Get-EditorHeader($path, $source, $hash) {
    $target = Join-Path $editor $path
    if (-not (Test-Path -LiteralPath $target)) {
        Invoke-WebRequest "https://raw.githubusercontent.com/$source" -UseBasicParsing -OutFile $target
    }
    if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $hash) {
        throw "Unexpected content in $target. Remove the cached header and rebuild."
    }
}
$stretch = 'Signalsmith-Audio/signalsmith-stretch/a670068d9aeb64913331d5cc29337b19a457a7df'
$linear = 'Signalsmith-Audio/linear/7bb1c8f36794d6980080ce817c91f8da8fe56a66'
$dr = 'mackron/dr_libs/dfbebc36e7a17a0f9511798c1bd77d96f0e74413'
Get-EditorHeader 'signalsmith-stretch.h' "$stretch/signalsmith-stretch.h" '1188667959AC19DD40C0A6ABBCE694E44705615EC4F0E8DB8AF0F1CFB4C5DEA7'
Get-EditorHeader 'signalsmith-linear\fft.h' "$linear/fft.h" 'FB55F69AC14CDBAC66B9C76053069FF63BC36D18AF20D8C028B9ACC0AAD6516A'
Get-EditorHeader 'signalsmith-linear\stft.h' "$linear/stft.h" '20F3695BB8D162CF4B3F1AACDCA477F0C8A301FFEBD6FEC53B437E9CE623462B'
Get-EditorHeader 'dr_wav.h' "$dr/dr_wav.h" 'B5E762ADF507B1D7ED02BC479475B5520A80522F32FA8E25701C4279E50F5969'

$buildId = [guid]::NewGuid().ToString('N')
$layoutKind = if ($Portable) { 'portable' } else { 'deploy' }
$layout = (New-Item -ItemType Directory (Join-Path $build "$layoutKind-x64-$version-$buildId")).FullName
$packages = (New-Item -ItemType Directory -Force (Join-Path $build 'packages')).FullName
$intermediate = Join-Path $build "obj\x64\$Configuration"
$buildOptions = @()
if ($Portable) {
    $intermediate = Join-Path $build "obj\x64\portable\$Configuration"
    $buildOptions = @('-p:WindowsPackageType=None', '-p:AppxPackage=false', '-p:WindowsAppSDKSelfContained=true',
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

    # Keep neutral resources and the English and Ukrainian candidates in the bundled PRI files.
    $filterConfig = Join-Path $build "runtime-pri-config-$buildId.xml"
    $index = $config.resources.index
    foreach ($node in $index.SelectNodes('indexer-config[@type!="folder"]')) {
        [void] $index.RemoveChild($node)
    }
    $indexer = $config.CreateElement('indexer-config')
    $indexer.SetAttribute('type', 'priinfo')
    foreach ($attribute in 'emitStrings','emitPaths','emitEmbeddedData') { $indexer.SetAttribute($attribute, 'true') }
    [void] $index.AppendChild($indexer)
    $config.Save($filterConfig)

    foreach ($runtimePri in (Get-ChildItem -LiteralPath $layout -Filter '*.pri' -File)) {
        $filterRoot = (New-Item -ItemType Directory (Join-Path $build "pri-$buildId-$($runtimePri.BaseName)")).FullName
        $dump = Join-Path $filterRoot "$($runtimePri.Name).xml"
        $log = Join-Path $build "makepri-$buildId-$($runtimePri.BaseName).log"
        & $makePri dump /if $runtimePri.FullName /dt detailed /of $dump /o > $log
        if ($LASTEXITCODE) { throw "Could not read $($runtimePri.Name)." }
        $resources = [xml]::new()
        $resources.Load($dump)
        $resourceMap = $resources.DocumentElement.SelectSingleNode('ResourceMap').GetAttribute('name')
        foreach ($candidate in $resources.SelectNodes('//Candidate[QualifierSet/Qualifier[@name="Language"]]')) {
            $language = $candidate.SelectSingleNode('QualifierSet/Qualifier[@name="Language"]').GetAttribute('value')
            if ($language -notmatch $runtimeLanguages) {
                [void] $candidate.ParentNode.RemoveChild($candidate)
            }
        }
        $resources.Save($dump)
        & $makePri new /pr $filterRoot /cf $filterConfig /in $resourceMap /of $runtimePri.FullName /o >> $log
        if ($LASTEXITCODE) { throw "Could not rebuild $($runtimePri.Name)." }
        Copy-Item -LiteralPath $runtimePri.FullName -Destination $priRoot
    }
}
& $makePri new /pr $priRoot /cf $priConfig @priOptions /of $resourceIndex /o > (Join-Path $build 'makepri.log')
if ($LASTEXITCODE) { throw 'Could not index Sound Desk resources.' }

$configurationSuffix = if ($Configuration -eq 'Debug') { '_Debug' } else { '' }
if ($Portable) {
    $nugetConfig = [xml](Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'packages.config'))
    foreach ($component in 'Runtime','WinUI') {
        $sdkPackage = $nugetConfig.packages.package | Where-Object id -eq "Microsoft.WindowsAppSDK.$component"
        $packageDirectory = Join-Path $PSScriptRoot "packages\$($sdkPackage.id).$($sdkPackage.version)"
        Copy-Item -LiteralPath (Join-Path $packageDirectory 'license.txt') -Destination (Join-Path $layout "WindowsAppSDK-$component-License.txt")
        Copy-Item -LiteralPath (Join-Path $packageDirectory 'NOTICE.txt') -Destination (Join-Path $layout "WindowsAppSDK-$component-Notice.txt")
    }

    $launcher = (New-Item -ItemType Directory (Join-Path $build "launcher-$buildId")).FullName
    $zip = Join-Path $launcher 'payload.zip'
    $excluded = @('SoundDesk.pdb','SoundDesk.lib','SoundDesk.exp')
    $excluded += Get-ChildItem -LiteralPath $layout -Filter '*.mui' -File -Recurse |
        Where-Object { $_.Directory.Parent.FullName -eq $layout -and $_.Directory.Name -notmatch $runtimeLanguages } |
        ForEach-Object { $_.Directory.Name } | Select-Object -Unique
    $files = Get-ChildItem -LiteralPath $layout | Where-Object Name -NotIn $excluded
    Compress-Archive -LiteralPath $files.FullName -DestinationPath $zip
    $digest = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $icon = (Join-Path $PSScriptRoot 'Assets\SoundDesk.ico').Replace('\', '/')
    @"
1 ICON "$icon"
101 RCDATA "$($zip.Replace('\', '/'))"
STRINGTABLE
BEGIN
    102 "$digest"
END
"@ | Set-Content -LiteralPath (Join-Path $launcher 'Launcher.rc') -Encoding Unicode

    & $msbuild (Join-Path $PSScriptRoot 'SoundDeskLauncher.vcxproj') -p:Configuration=Release -p:Platform=x64 `
        "-p:LauncherDirectory=$launcher" -nologo -v:minimal
    if ($LASTEXITCODE) { throw 'Sound Desk launcher compilation failed.' }
    $exe = Join-Path $packages "SoundDesk$configurationSuffix.exe"
    Move-Item -LiteralPath (Join-Path $launcher 'SoundDesk.exe') -Destination $exe -Force
    Get-Item -LiteralPath $exe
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
