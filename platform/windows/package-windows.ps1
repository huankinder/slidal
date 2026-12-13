param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [Parameter(Mandatory)][string]$Archive,
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+(-(alpha|beta)\.[0-9]+|-(dev|nightly)\.[0-9]+\.[0-9]+)?$')][string]$InstallerVersion,
    [string]$InstallerCompiler = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$archivePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Archive)
$output = Split-Path -Parent $archivePath
$staging = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString()))

try {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $dumpbin = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\dumpbin.exe' | Select-Object -First 1
    if (-not $dumpbin) {
        throw 'Could not locate the x64 Visual Studio dumpbin tool.'
    }

    # A previous shared build may have left a DLL beside a standalone executable.
    $needsSlintDll = $false
    foreach ($binary in 'slidal.exe', 'slint_cpp.dll') {
        if ($binary -eq 'slint_cpp.dll' -and -not $needsSlintDll) {
            continue
        }
        Copy-Item -LiteralPath (Join-Path $build $binary) -Destination $staging.FullName
        $imports = & $dumpbin /dependents (Join-Path $staging.FullName $binary)
        if ($LASTEXITCODE -ne 0) {
            throw "Could not inspect imports for $binary."
        }
        foreach ($line in $imports) {
            if ($line -notmatch '^\s+([\w.-]+\.dll)\s*$') {
                continue
            }
            $dll = $Matches[1]
            if ($binary -eq 'slidal.exe' -and $dll -eq 'slint_cpp.dll') {
                $needsSlintDll = $true
                continue
            }
            if ($dll -eq 'mfplat.dll' -or $dll -match '^(api|ext)-ms-win-(?!crt-)') {
                continue
            }
            if ($dll -match '^(vcruntime|msvcp\d|msvcr\d|concrt|vcomp|ucrtbase[d.]|api-ms-win-crt)' -or
                -not (Test-Path -LiteralPath (Join-Path "$env:SystemRoot\System32" $dll) -PathType Leaf)) {
                throw "$binary imports an unpackaged DLL: $dll"
            }
        }
    }

    $sourceLicenses = Join-Path $root 'LICENSES'
    Copy-Item -LiteralPath "$sourceLicenses/GPL-3.0-or-later.txt" -Destination (Join-Path $staging.FullName 'LICENSE')
    $licenses = New-Item -ItemType Directory -Path (Join-Path $staging.FullName 'licenses')
    Copy-Item -LiteralPath "$sourceLicenses/OFL-1.1.txt" -Destination "$licenses/OFL-JetbrainsMono.txt"
    Copy-Item -LiteralPath "$sourceLicenses/OFL-1.1-RFN.txt" -Destination "$licenses/OFL-Quicksand.txt"
    @(
        'Font Awesome Free v7.3.1 icon path data, copyright 2026 Fonticons, Inc.'
        'https://fontawesome.com/license/free'
        ''
        (Get-Content -LiteralPath "$sourceLicenses/CC-BY-4.0.txt" -Raw -Encoding utf8)
    ) | Set-Content -LiteralPath "$licenses/FontAwesome.txt" -Encoding utf8
    Copy-Item -LiteralPath "$sourceLicenses/Apache-2.0.txt" -Destination $licenses.FullName
    Copy-Item -LiteralPath "$sourceLicenses/LGPL-2.1-or-later.txt" -Destination "$licenses/FAAD.txt"
    $sources = @{}
    foreach ($dependency in Get-ChildItem -Path "$build/_deps/*-src" -Directory) {
        $sources[$dependency.Name -replace '-src$'] = $dependency.FullName
    }
    # FetchContent can reuse source trees from another build directory.
    foreach ($line in Get-Content -LiteralPath "$build/CMakeCache.txt") {
        if ($line -match '^FETCHCONTENT_SOURCE_DIR_([^:]+):PATH=(.+)$') {
            $sources[$Matches[1].ToLowerInvariant()] = $Matches[2]
        }
    }
    Copy-Item -LiteralPath "$($sources['bento4'])/Documents/LICENSE.txt" -Destination "$licenses/Bento4.txt"
    Copy-Item -LiteralPath "$($sources['slint'])/LICENSES" -Destination "$licenses/Slint" -Recurse
    foreach ($name in $sources.Keys) {
        foreach ($notice in Get-ChildItem -LiteralPath $sources[$name] -File | Where-Object Name -Match '^(LICENSE|COPYING|NOTICE|COPYRIGHT)([.-]|$)') {
            Copy-Item -LiteralPath $notice.FullName -Destination (Join-Path $licenses.FullName "$name-$($notice.Name)")
        }
    }

    [IO.Directory]::CreateDirectory($output) | Out-Null
    Compress-Archive -Path "$($staging.FullName)/*" -DestinationPath $archivePath -Force
    if ($InstallerVersion) {
        $setupName = "$([IO.Path]::GetFileNameWithoutExtension($archivePath))-setup"
        $nativeVersion = ($InstallerVersion -split '-', 2)[0]
        & $InstallerCompiler "/DAppVersion=$InstallerVersion" "/DNativeVersion=$nativeVersion" "/DStageDirectory=$($staging.FullName)" "/O$output" "/F$setupName" "$PSScriptRoot\windows-installer.iss"
        if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE." }
    }
} finally {
    Remove-Item -LiteralPath $staging.FullName -Recurse -Force
}
