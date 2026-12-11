param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [string]$Distribution = 'Ubuntu-24.04'
)

$ErrorActionPreference = 'Stop'
$linuxSourceOutput = & wsl.exe -d $Distribution --exec wslpath -a -u $PSScriptRoot.Replace('\', '/')
if ($LASTEXITCODE -or -not $linuxSourceOutput) { throw 'Cannot locate source directory in WSL' }
$linuxSource = ([string]$linuxSourceOutput).Trim()
$linuxBuild = "$linuxSource/build/linux-generic-$($Configuration.ToLowerInvariant())"
$configureArguments = @('-S', $linuxSource, '-B', $linuxBuild, '-G', 'Unix Makefiles', "-DCMAKE_BUILD_TYPE=$Configuration", '-DBUILD_TESTING=ON')
& wsl.exe -d $Distribution --exec cmake @configureArguments
if ($LASTEXITCODE) { throw 'CMake configure failed' }
& wsl.exe -d $Distribution --exec cmake --build $linuxBuild --parallel 4
if ($LASTEXITCODE) { throw 'Build failed' }
& wsl.exe -d $Distribution --exec ctest --test-dir $linuxBuild --output-on-failure --output-junit "$linuxBuild/validation.xml"
if ($LASTEXITCODE) { throw 'Numerical validation failed' }
& wsl.exe -d $Distribution --exec "$linuxBuild/hydro_model" --capabilities
if ($LASTEXITCODE) { throw 'Native executable check failed' }
