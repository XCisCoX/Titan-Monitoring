[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)]
    [string] $ServiceExecutable,
    [switch] $StartService
)
$ErrorActionPreference = 'Stop'
$source = Get-Item -LiteralPath $ServiceExecutable
if ($source.PSIsContainer -or $source.Name -ine 'TitanService.exe') {
    throw 'Select TitanService.exe from a trusted TITAN distribution.'
}
if (Get-Service -Name TitanService -ErrorAction SilentlyContinue) {
    throw 'TitanService already exists. Remove the existing service before reinstalling.'
}
$root = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'TITAN Kernel Observatory'
$installed = Join-Path $root 'TitanService.exe'
if ($PSCmdlet.ShouldProcess($installed, 'Install TITAN collector service under Program Files')) {
    if (Test-Path -LiteralPath $root) {
        $folder = Get-Item -LiteralPath $root -Force
        if (-not $folder.PSIsContainer -or ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'The installation path must be a regular Program Files directory.'
        }
    } else {
        New-Item -ItemType Directory -Path $root | Out-Null
    }
    if (Test-Path -LiteralPath $installed) {
        $target = Get-Item -LiteralPath $installed -Force
        if ($target.PSIsContainer -or ($target.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'The service destination must be a regular file.'
        }
    }
    if ($source.FullName -ne $installed) {
        Copy-Item -LiteralPath $source.FullName -Destination $installed
    }
    New-Service -Name TitanService -BinaryPathName ('"' + $installed + '"') -DisplayName 'TITAN Kernel Observatory Collector' -StartupType Manual | Out-Null
    if ($StartService) { Start-Service -Name TitanService }
}

