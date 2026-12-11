param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [string]$Distribution = 'Ubuntu-24.04',
    [int]$Port = 8080,
    [string]$BindAddress = '127.0.0.1',
    [string]$DataRoot,
    [string]$Config
)

$ErrorActionPreference = 'Stop'
if (-not $DataRoot) { $DataRoot = $PSScriptRoot }
if (-not $Config) { $Config = Join-Path $PSScriptRoot 'config\service_example.json' }
$resolvedData = (Resolve-Path -LiteralPath $DataRoot).ProviderPath
$resolvedConfig = (Resolve-Path -LiteralPath $Config).ProviderPath
$resolvedProgram = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "build\linux-generic-$($Configuration.ToLowerInvariant())\hydro_model")).ProviderPath
$linuxData = (& wsl.exe -d $Distribution --exec wslpath -a -u $resolvedData.Replace('\', '/')).Trim()
if ($LASTEXITCODE) { throw 'Cannot resolve data_root in WSL' }
$linuxConfig = (& wsl.exe -d $Distribution --exec wslpath -a -u $resolvedConfig.Replace('\', '/')).Trim()
if ($LASTEXITCODE) { throw 'Cannot resolve config in WSL' }
$linuxProgram = (& wsl.exe -d $Distribution --exec wslpath -a -u $resolvedProgram.Replace('\', '/')).Trim()
if ($LASTEXITCODE) { throw 'Cannot resolve executable in WSL' }
& wsl.exe -d $Distribution --exec $linuxProgram --serve --data-root $linuxData --config $linuxConfig --host $BindAddress --port $Port
if ($LASTEXITCODE) { throw 'API service stopped with an error' }
