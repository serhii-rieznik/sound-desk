@echo off
setlocal
set "SOUNDDESK_FOLDER=%~dp0"

"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -Command ^
    "$ErrorActionPreference = 'Stop';" ^
    "function Get-Runtime { Get-AppxPackage -Name Microsoft.WindowsAppRuntime.2 -PackageTypeFilter Framework | Where-Object { $_.Architecture -eq 'X64' -and $_.Version -ge [version]'2.4.0.0' } };" ^
    "$app = Join-Path $env:SOUNDDESK_FOLDER 'SoundDesk\SoundDesk.exe';" ^
    "if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { throw 'Extract the entire ZIP before starting Sound Desk.' }" ^
    "if (-not (Get-Runtime)) {" ^
    "    Write-Host 'Downloading the Windows App Runtime from Microsoft...';" ^
    "    $installer = Join-Path ([IO.Path]::GetTempPath()) ('SoundDeskRuntime-' + [guid]::NewGuid().ToString('N') + '.exe');" ^
    "    try {" ^
    "        Invoke-WebRequest -UseBasicParsing -Uri 'https://aka.ms/windowsappsdk/2.4/2.4.0/windowsappruntimeinstall-x64.exe' -OutFile $installer -TimeoutSec 120;" ^
    "        $signature = Get-AuthenticodeSignature -LiteralPath $installer;" ^
    "        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.GetNameInfo('SimpleName', $false) -ne 'Microsoft Corporation') { throw 'The runtime installer did not have a valid Microsoft signature.' }" ^
    "        $process = [Diagnostics.Process]::Start($installer, '--quiet');" ^
    "        $process.WaitForExit();" ^
    "        if ($process.ExitCode -ne 0 -or -not (Get-Runtime)) { throw ('Windows App Runtime setup failed with exit code {0}.' -f $process.ExitCode) }" ^
    "    } finally { Remove-Item -LiteralPath $installer -ErrorAction SilentlyContinue }" ^
    "}" ^
    "$startup = [Diagnostics.ProcessStartInfo]::new($app);" ^
    "$startup.WorkingDirectory = [IO.Path]::GetDirectoryName($app);" ^
    "[void][Diagnostics.Process]::Start($startup);"

if errorlevel 1 (
    echo.
    pause
    exit /b 1
)
